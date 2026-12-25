// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Interior source preparation: two-sided ceiling/clearance queries and hue-preserving bounds.

#include "polaris/enhanced/lighting/interior_lights.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <numbers>
#include <optional>
#include <utility>

#include "polaris/enhanced/lighting/bake_math.h"
#include "polaris/enhanced/lighting/bake_scene.h"
#include "polaris/enhanced/lighting/bake_transport.h"
#include "polaris/enhanced/lighting/ceiling_clearance.h"

namespace openrac::lighting {
namespace {
using bake_detail::add;
using bake_detail::authored_warnings;
using bake_detail::cross;
using bake_detail::dot;
using bake_detail::finite;
using bake_detail::fixture_clearance_field;
using bake_detail::mul;
using bake_detail::unit;

// Query margins and enclosure thresholds are artistic placement proxies, not a navigation model.
constexpr float kBias = .01f;
constexpr float kFloorOffset = 1;
constexpr float kMinimumHeight = 3;
constexpr float kCeilingSearchDistance = 8;
constexpr float kCeilingVisibilityStep = .5f;
constexpr float kHorizontalNormal = .65f;
constexpr float kWallDistance = 24;
constexpr unsigned kWallDirections = 8;
constexpr unsigned kMinimumWalls = 5;
// Two elevation bands reject low fences, while upper-hemisphere rays detect open courtyards.
constexpr float kUpperWallFraction = .5f;
constexpr unsigned kSkyRings = 4;
constexpr unsigned kMaximumSkyEscapes = 2;
constexpr float kSkyDistance = 128;
constexpr unsigned kCeilingSamplesPerAxis = 3;  // Centre and neighbouring ceiling samples.
constexpr float kFloorBand = 4;
constexpr float kEmitterReach = 8;
// A fixed estimate avoids fitting the new sources to a camera or changing the transport sequence.
constexpr unsigned kReferenceSamples = 128;

// Rejects nonfinite controls and bounds the generated source energy.
void validate_ceiling(const CeilingLightSettings& settings) {
    const float positive[] =
        {settings.ceiling_limit, settings.half_extent, settings.separation, settings.max_height};

    for (float value : positive) {
        if (!std::isfinite(value) || value <= 0) {
            throw std::runtime_error("invalid interior light limit");
        }
    }

    if (!std::isfinite(settings.ceiling_strength) || settings.ceiling_strength < 0
        || settings.ceiling_strength > 1 || settings.max_height <= kMinimumHeight
        || !std::isfinite(settings.intensity) || settings.intensity < 0 || settings.intensity > 64
        || !std::isfinite(settings.downward_scale) || settings.downward_scale < 0
        || settings.downward_scale > 64 || !std::isfinite(settings.upward_scale)
        || settings.upward_scale < 0 || settings.upward_scale > 1
        || !std::isfinite(settings.min_clearance) || settings.min_clearance <= 0
        || settings.min_clearance > 128 || !std::isfinite(settings.downward_offset)
        || settings.downward_offset < 0
        || (settings.colour
            && (!finite(*settings.colour)
                || *std::min_element(settings.colour->begin(), settings.colour->end()) < 0
                || *std::max_element(settings.colour->begin(), settings.colour->end()) > 1))) {
        throw std::runtime_error("invalid ceiling light settings");
    }
}

void validate_inputs(
    std::span<const InteriorLightSeed> seeds, const InteriorLightSettings& settings
) {
    validate_ceiling(settings);

    if (!std::isfinite(settings.emission_limit) || settings.emission_limit <= 0
        || !std::isfinite(settings.point_limit) || settings.point_limit <= 0
        || !std::isfinite(settings.emitter_boost) || settings.emitter_boost < 1
        || settings.emitter_boost > 4 || settings.max_lights > kMaximumInteriorLightsPerLevel
        || settings.max_per_region > kMaximumInteriorLightsPerRegion || seeds.size() > 100'000) {
        throw std::runtime_error("invalid interior light settings");
    }

    for (const auto& seed : seeds) {
        if (!finite(seed.position) || !finite(seed.colour) || !finite(seed.up) || seed.up[2] <= 0
            || std::abs(dot(seed.up, seed.up) - 1) > 1e-4f
            || *std::min_element(seed.colour.begin(), seed.colour.end()) < 0) {
            throw std::runtime_error("invalid interior light seed");
        }

        if (seed.ceiling) {
            validate_ceiling(*seed.ceiling);
        }
    }
}

Float3 ceiling_mood(const InteriorLightSeed& seed, const CeilingLightSettings& settings) {
    return mul(settings.colour.value_or(seed.colour), settings.intensity);
}

// Orthonormal frame for rays around the local deck normal.
struct CeilingFrame {
    Float3 right;    // First axis in the deck plane.
    Float3 forward;  // Second axis in the deck plane.
    Float3 up;       // Normal pointing toward the ceiling.
};

// Requires surrounding geometry at a given height, independent of authored normals or winding.
bool surrounded(
    const bake_detail::Scene& acceleration, Float3 receiver, const CeilingFrame& frame
) {
    unsigned walls = 0;

    // Horizontal tests depend only on geometry, never authored normals or winding.
    for (unsigned n = 0; n < kWallDirections; ++n) {
        const float angle = 2 * bake_detail::kPi * static_cast<float>(n) / kWallDirections;

        walls += acceleration.occluded(
            receiver,
            add(mul(frame.right, std::cos(angle)), mul(frame.forward, std::sin(angle))),
            kBias,
            kWallDistance
        );
    }

    return walls >= kMinimumWalls;
}

// A few blocked overhead directions alone cannot turn an outdoor overhang into a room.
bool enclosed(
    const bake_detail::Scene& acceleration,
    Float3 receiver,
    float ceiling_height,
    const CeilingFrame& frame
) {
    // Low walls must not count as room enclosure above the player's head.
    if (!surrounded(acceleration, receiver, frame)
        || !surrounded(
            acceleration, add(receiver, mul(frame.up, ceiling_height * kUpperWallFraction)), frame
        )) {
        return false;
    }

    unsigned escapes = 0;

    // Uniform solid-angle elevation bands include low-angle openings beneath broad roofs.
    for (unsigned ring = 0; ring < kSkyRings; ++ring) {
        const float z = (static_cast<float>(ring) + .5f) / kSkyRings;
        const float radius = std::sqrt(1 - z * z);

        // Look for walls around the point.
        for (unsigned n = 0; n < kWallDirections; ++n) {
            const float angle = 2 * bake_detail::kPi
                                * (static_cast<float>(n) + .5f * static_cast<float>(ring))
                                / kWallDirections;
            escapes += !acceleration.occluded(
                receiver,
                add(add(mul(frame.right, radius * std::cos(angle)),
                        mul(frame.forward, radius * std::sin(angle))),
                    mul(frame.up, z)),
                kBias,
                kSkyDistance
            );

            // More than two open directions out of 32 is insufficient evidence of an enclosed room.
            if (escapes > kMaximumSkyEscapes) {
                return false;
            }
        }
    }

    return true;
}

// Returns a downward geometric normal for a ceiling hit, independent of mesh winding.
Float3 ceiling_normal(const RTCRayHit& hit, Float3 up) {
    const auto normal = unit({hit.hit.Ng_x, hit.hit.Ng_y, hit.hit.Ng_z});

    // Ceiling sources emit into the room below, even when triangle winding points upward.
    return mul(normal, dot(normal, up) > 0 ? -1.f : 1.f);
}

// Averages a local ceiling footprint, excluding steep faces and hits on unrelated storeys.
Float3 average_ceiling_normal(
    const bake_detail::Scene& acceleration,
    Float3 receiver,
    const RTCRayHit& centre,
    const CeilingFrame& frame,
    const CeilingLightSettings& settings
) {
    Float3 sum = ceiling_normal(centre, frame.up);

    // A regular footprint approximates the ceiling surface covered by the source rectangle.
    for (unsigned y = 0; y < kCeilingSamplesPerAxis; ++y) {
        // Sample the ceiling on a grid.
        for (unsigned x = 0; x < kCeilingSamplesPerAxis; ++x) {
            // The central hit already contributes once.
            if (x == 1 && y == 1) {
                continue;
            }

            const auto offset =
                add(mul(frame.right, (static_cast<float>(x) - 1) * settings.half_extent),
                    mul(frame.forward, (static_cast<float>(y) - 1) * settings.half_extent));
            const auto hit =
                acceleration.trace(add(receiver, offset), frame.up, kBias, settings.max_height);

            // Nearby samples must describe the same approximate roof height as the central hit.
            if (hit.hit.geomID == RTC_INVALID_GEOMETRY_ID
                || std::abs(hit.ray.tfar - centre.ray.tfar) > 2 * settings.half_extent) {
                continue;
            }

            const auto normal = ceiling_normal(hit, frame.up);

            // Walls or sharply inclined details must not pull the source sideways.
            if (-dot(normal, frame.up) >= kHorizontalNormal) {
                sum = add(sum, normal);
            }
        }
    }

    return unit(sum);
}

// Returns a rectangle aligned beneath the local ceiling, or no source when clearance is uncertain.
std::optional<BakeAreaEmitter> ceiling_light(
    const bake_detail::Scene& acceleration,
    const InteriorLightSeed& seed,
    const CeilingLightSettings& settings,
    InteriorLightReport& report
) {
    // Choose a reference axis that cannot become parallel to the deck normal.
    const Float3 axis = std::abs(seed.up[1]) < .9f ? Float3{0, 1, 0} : Float3{1, 0, 0};
    const auto right = unit(cross(axis, seed.up));
    const CeilingFrame frame{right, cross(seed.up, right), seed.up};
    const auto receiver = add(seed.position, mul(frame.up, kFloorOffset));
    const auto hit = acceleration.trace(receiver, frame.up, kBias, settings.max_height);

    // Low obstacles and steep surfaces are not plausible ceiling patches.
    if (hit.hit.geomID == RTC_INVALID_GEOMETRY_ID || hit.ray.tfar < kMinimumHeight
        || -dot(ceiling_normal(hit, frame.up), frame.up) < kHorizontalNormal
        || (!seed.authored_anchor && !enclosed(acceleration, receiver, hit.ray.tfar, frame))) {
        return std::nullopt;
    }

    const auto normal = average_ceiling_normal(acceleration, receiver, hit, frame, settings);
    const auto tangent = unit(cross(normal, frame.forward));
    const auto ceiling = add(receiver, mul(frame.up, hit.ray.tfar));
    const auto axis_u = mul(tangent, settings.half_extent);
    const auto axis_v = mul(cross(normal, tangent), settings.half_extent);
    const float first = settings.min_clearance + settings.downward_offset;

    const float last =
        std::min(first + kCeilingSearchDistance, (hit.ray.tfar - kBias) / -dot(normal, frame.up));

    if (first > last) {
        ++report.clearance_rejected;
        return std::nullopt;
    }

    const auto field = fixture_clearance_field(
        acceleration, {ceiling, axis_u, axis_v, {}}, settings.min_clearance, {first, last}
    );

    // The seed establishes the room's air side, including inside a fully enclosed room.
    const auto visible = [&](const Float3& point) {
        const auto delta = add(point, mul(receiver, -1));
        const float distance = std::sqrt(dot(delta, delta));

        return distance > kBias
               && !acceleration.occluded(receiver, mul(delta, 1 / distance), kBias, distance);
    };

    for (float offset = field.first_clear(first, settings.min_clearance); offset <= last;
         offset = field.first_clear(offset + kCeilingVisibilityStep, settings.min_clearance)) {
        const auto position = add(ceiling, mul(normal, offset));

        if (!visible(position)) {
            continue;
        }

        bool corners_visible = true;

        for (const float u : {-1.f, 1.f}) {
            for (const float v : {-1.f, 1.f}) {
                const auto corner = add(position, add(mul(axis_u, u), mul(axis_v, v)));

                corners_visible = corners_visible && visible(corner);
            }
        }

        if (corners_visible) {
            const float height = dot(add(position, mul(receiver, -1)), frame.up);
            const float area = 4 * settings.half_extent * settings.half_extent;

            // Convert the desired reflected radiance into irradiance at the fitted height.
            const auto radiance =
                mul(ceiling_mood(seed, settings),
                    std::numbers::pi_v<float> * settings.ceiling_strength * height * height / area);

            return BakeAreaEmitter{position, axis_u, axis_v, radiance};
        }
    }

    ++report.clearance_rejected;

    return std::nullopt;
}

struct CeilingCandidate {
    BakeAreaEmitter light;
    const InteriorLightSeed& seed;
    const CeilingLightSettings& settings;
    float nearest = std::numeric_limits<float>::infinity();
};

// Scores clearance in the deck plane. One unit of score leaves both the requested centre
// spacing and enough room for the projected outlines of both rectangles.
float fixture_spacing(
    const bake_detail::Scene& acceleration, const CeilingCandidate& a, const CeilingCandidate& b
) {
    const auto axis = a.seed.up == b.seed.up ? a.seed.up : Float3{0, 0, 1};
    const auto delta = add(a.light.position, mul(b.light.position, -1));
    const float height = dot(delta, axis);
    const auto planar = add(delta, mul(axis, -height));
    const float distance = std::sqrt(dot(planar, planar));
    const auto direction = distance > 0 ? mul(planar, 1 / distance) : Float3{};

    const float footprint =
        std::abs(dot(a.light.axis_u, direction)) + std::abs(dot(a.light.axis_v, direction))
        + std::abs(dot(b.light.axis_u, direction)) + std::abs(dot(b.light.axis_v, direction));
    const float spacing = std::max({a.settings.separation, b.settings.separation, footprint});
    const float score = distance / spacing;

    // A floor between two distinct receiver decks may give each storey its own fixtures.
    // Different fixture heights within one room still compete for the same space.
    if (score < 1 && std::abs(height) >= kFloorBand
        && std::abs(dot(add(a.seed.position, mul(b.seed.position, -1)), axis)) >= kFloorBand) {
        const float length = std::sqrt(dot(delta, delta));

        if (acceleration
                .occluded(b.light.position, mul(delta, 1 / length), kBias, length - kBias)) {
            return std::numeric_limits<float>::infinity();
        }
    }

    return score;
}

// Applies one scalar bound, preserving RGB ratios even when one channel reaches the limit.
bool boost_colour(Float3& colour, float requested, float limit, InteriorLightReport& report) {
    const float peak = *std::max_element(colour.begin(), colour.end());

    // Zero emission is not evidence of an authored source.
    if (peak <= 0) {
        return false;
    }

    const float gain = std::max(1.f, std::min(requested, limit / peak));

    report.capped += gain < requested;
    colour = mul(colour, gain);

    return gain > 1;
}

// Requires a nearby labelled receiver with an unobstructed path to the existing source.
bool near_interior(
    const bake_detail::Scene& acceleration,
    Float3 position,
    std::span<const InteriorLightSeed> seeds
) {
    return std::any_of(seeds.begin(), seeds.end(), [&](const InteriorLightSeed& seed) {
        const auto receiver = add(seed.position, mul(seed.up, kFloorOffset));
        const auto delta = add(position, mul(receiver, -1));
        const float distance = std::sqrt(dot(delta, delta));
        // A finite segment avoids boosting emitters behind walls or on another storey.
        return distance > kBias && distance < kEmitterReach
               && !acceleration.occluded(receiver, unit(delta), kBias, distance - kBias);
    });
}

// Boosts only existing sources visible from accepted interior samples; source colours retain their hue.
void boost_existing(
    BakeScene& scene,
    const bake_detail::Scene& acceleration,
    std::span<const InteriorLightSeed> seeds,
    const InteriorLightSettings& settings,
    InteriorLightReport& report
) {
    // Surface emission retains its authored texture and hue.
    for (auto& triangle : scene.triangles) {
        const auto centre =
            mul(add(add(triangle.vertices[0], triangle.vertices[1]), triangle.vertices[2]),
                1.f / 3);

        // Explicit bake settings must retain their configured radiance.
        if (!triangle.fixed_emission
            && *std::max_element(triangle.emission.begin(), triangle.emission.end()) > 0
            && near_interior(acceleration, centre, seeds)) {
            report.boosted_surfaces += boost_colour(
                triangle.emission, settings.emitter_boost, settings.emission_limit, report
            );
        }
    }

    // Finite authored lights use a separate intensity limit because their units differ.
    for (auto& light : scene.point_emitters) {
        // Lights near interiors are boosted.
        if (near_interior(acceleration, light.position, seeds)) {
            report.boosted_points +=
                boost_colour(light.intensity, settings.emitter_boost, settings.point_limit, report);
        }
    }
}

// Generates a bounded source list while acceleration still refers to the unchanged geometry.
InteriorLightReport generate_lights(
    BakeScene& scene,
    std::span<const InteriorLightSeed> seeds,
    const InteriorLightSettings& settings
) {
    const bake_detail::Scene acceleration(scene, {}, {.prepare_emission_averages = false});
    InteriorLightReport report;

    report.authored_clearance_warnings = authored_warnings(acceleration, settings.min_clearance);

    if (settings.max_lights == 0 || settings.max_per_region == 0) {
        report.budget_skipped = seeds.size();
        return report;
    }

    std::map<unsigned, unsigned> counts;
    std::vector<InteriorLightSeed> accepted;
    std::vector<CeilingCandidate> candidates;

    for (const auto& seed : seeds) {
        const auto& ceiling =
            seed.ceiling ? *seed.ceiling : static_cast<const CeilingLightSettings&>(settings);

        if (const auto light = ceiling_light(acceleration, seed, ceiling, report)) {
            candidates.push_back({*light, seed, ceiling});
            counts.try_emplace(seed.region, 0);
        } else {
            ++report.rejected;
        }
    }

    // Farthest-first placement fills gaps instead of favouring adjacent seeds that happen to be
    // listed earlier. Input order only breaks ties, including the first source in a room.
    while (report.lights.size() < settings.max_lights) {
        CeilingCandidate* next = nullptr;

        for (auto& candidate : candidates) {
            if (candidate.nearest >= 1 && counts.at(candidate.seed.region) < settings.max_per_region
                && (!next || candidate.nearest > next->nearest)) {
                next = &candidate;
            }
        }

        if (!next) {
            break;
        }

        const auto& seed = next->seed;
        const auto& ceiling = next->settings;

        accepted.push_back(seed);
        report.lights.push_back(next->light);
        report.ceiling.push_back(ceiling);
        report.receivers.push_back(add(seed.position, mul(seed.up, kFloorOffset)));
        report.receiver_up.push_back(seed.up);
        // Existing emitter estimates and generated targets must both use irradiance units.
        report.targets.push_back(
            mul(ceiling_mood(seed, ceiling), std::numbers::pi_v<float> * ceiling.ceiling_strength)
        );
        ++counts[seed.region];
        next->nearest = 0;

        for (auto& candidate : candidates) {
            if (candidate.nearest >= 1
                && counts.at(candidate.seed.region) < settings.max_per_region) {
                candidate.nearest =
                    std::min(candidate.nearest, fixture_spacing(acceleration, candidate, *next));
            }
        }
    }

    report.budget_skipped = static_cast<std::size_t>(
        std::ranges::count_if(candidates, [](const CeilingCandidate& candidate) {
            return candidate.nearest >= 1;
        })
    );
    boost_existing(scene, acceleration, accepted, settings, report);

    return report;
}

// Estimates visible existing sources after their boosts, then adds only the remaining approximate fill.
void reduce_existing_contribution(
    const BakeScene& scene,
    InteriorLightReport& report,
    bake_detail::EmissionAverageCache* emission_cache,
    BakeThreadPool* pool
) {
    // No lights, nothing to reduce.
    if (report.lights.empty()) {
        return;
    }

    const bake_detail::Scene acceleration(
        scene, {}, {.pool = pool, .emission_cache = emission_cache}
    );

    // A scalar residual retains the authored reference hue rather than forcing an RGB match.
    for (std::size_t n = 0; n < report.lights.size(); ++n) {
        Float3 existing{};
        bake_detail::Random random{1};

        // These samples are independent of the probe transport random streams.
        for (unsigned sample = 0; sample < kReferenceSamples; ++sample) {
            // Stop when no emitters are left.
            if (acceleration.emitters.empty()) {
                break;
            }

            const auto light =
                bake_detail::sample_emitter(acceleration, report.receivers[n], kBias, random);
            existing =
                add(existing,
                    mul(light.radiance_weight,
                        std::max(0.f, dot(light.direction, report.receiver_up[n]))
                            / kReferenceSamples));
        }

        report.existing.push_back(existing);
        const auto& target = report.targets[n];
        const float target_sum = target[0] + target[1] + target[2];
        const float existing_sum = existing[0] + existing[1] + existing[2];

        // A dark reference needs no generated fill; excess existing light is never subtracted.
        const float residual =
            target_sum > 0 ? std::clamp(1 - existing_sum / target_sum, 0.f, 1.f) : 0;
        auto& light = report.lights[n];

        light.radiance = mul(light.radiance, residual);
        const float peak = *std::max_element(light.radiance.begin(), light.radiance.end());

        // One scalar cap preserves chromaticity when the requested source is too bright.
        if (peak > report.ceiling[n].ceiling_limit) {
            light.radiance = mul(light.radiance, report.ceiling[n].ceiling_limit / peak);
            ++report.capped;
        }
    }
}
}  // namespace

void validate_ceiling_light_settings(const CeilingLightSettings& settings) {
    validate_ceiling(settings);
}

std::vector<Float3> authored_ceiling_clearance_warnings(const BakeScene& scene, float clearance) {
    if (scene.area_emitters.empty()) {
        return {};
    }

    const bake_detail::Scene acceleration(scene, {}, {.prepare_emission_averages = false});

    return authored_warnings(acceleration, clearance);
}

Result<InteriorLightReport> prepare_interior_lighting(
    BakeScene& scene,
    std::span<const InteriorLightSeed> seeds,
    const InteriorLightSettings& settings,
    bake_detail::EmissionAverageCache* emission_cache,
    BakeThreadPool* pool
) {
    // Validation errors cross the module boundary as a result, rather than an exception.
    try {
        validate_inputs(seeds, settings);
        bake_detail::validate_bake_scene(scene, BakeSettings{});
        auto report = generate_lights(scene, seeds, settings);

        reduce_existing_contribution(scene, report, emission_cache, pool);
        const auto first = scene.area_emitters.size();

        scene.area_emitters
            .insert(scene.area_emitters.end(), report.lights.begin(), report.lights.end());

        // Both directions scale the fitted radiance independently. Keep downward sources first.
        for (std::size_t i = 0; i < report.lights.size(); ++i) {
            const auto& ceiling = report.ceiling[i];
            auto& light = report.lights[i];

            if (ceiling.upward_scale > 0) {
                auto back = light;

                back.axis_v = mul(back.axis_v, -1);
                back.radiance = mul(back.radiance, ceiling.upward_scale);
                scene.area_emitters.push_back(back);
            }

            light.radiance = mul(light.radiance, ceiling.downward_scale);
            scene.area_emitters[first + i].radiance = light.radiance;
        }

        return report;
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}

}  // namespace openrac::lighting
