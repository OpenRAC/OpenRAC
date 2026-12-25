// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Ratchet's shadow projection and airborne flag of hero_shadow.h.

#include "polaris/features/scene/hero_shadow.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace openrac::scene {
namespace {
// Keeps invalid or upward authored lights from forming an unusable ground projection.
renderer::Vec3 ground_shadow_direction(renderer::Vec3 direction, renderer::Vec3 up) {
    using namespace renderer;
    const float length_squared = dot(direction, direction);

    // Degenerate directions fall back to a downward map, as before interpolation was enabled.
    if (!std::isfinite(length_squared) || length_squared <= 1e-8f || dot(direction, up) >= -1e-4f) {
        return {-up[0], -up[1], -up[2]};
    }

    return normalize(direction);
}

// The view of a local shadow map: where it looks from and how far it reaches.
struct LocalShadowView {
    renderer::Vec3 centre;     // The point the map is centred on.
    renderer::Vec3 direction;  // The light's direction.
    renderer::Vec3 up;         // The map's up.
    float half_extent;         // How far the map reaches each way from the centre.
    float upstream;            // How far the eye sits before the centre.
    float reach;               // How far the map reaches past the eye.
};

// Returns an orthographic view along the light's direction centred on the centre of `view_spec`:
// `half_extent` wide each way, from `upstream` units before the centre to `reach` units past that
// eye, with `up` as the map's up.
renderer::Mat4 local_shadow_projection(const LocalShadowView& view_spec) {
    using namespace renderer;
    Vec3 eye = view_spec.centre;

    // Back the eye up the light from the centre.
    for (unsigned axis = 0; axis < 3; ++axis) {
        eye[axis] -= view_spec.direction[axis] * view_spec.upstream;
    }

    const auto view = look_along(eye, view_spec.direction, view_spec.up);
    // OpenGL reverse Z: near z=0 -> +1, far z=-reach -> -1.
    Mat4 projection = identity();

    projection[0] = projection[5] = 1 / view_spec.half_extent;
    projection[10] = 2 / view_spec.reach;
    projection[14] = 1;

    return multiply(projection, view);
}
}  // namespace

float hero_shadow_blend(bool airborne, double seconds, ShadowTransition& transition) {
    // Both directions use the same 200-ms transition after the airborne gate qualifies take-off.
    constexpr double kTransitionSeconds = 0.2;
    constexpr double kResetGapSeconds = 1.0;
    const float target = airborne ? 1.0f : 0.0f;
    const double elapsed = seconds - transition.previous_seconds;

    // Hidden shadows, clock resets and loading gaps must not animate stale history.
    if (transition.previous_seconds < 0 || !std::isfinite(seconds) || elapsed < 0
        || elapsed > kResetGapSeconds) {
        transition.value = target;
        transition.origin = target;
        transition.target = target;
        transition.started_seconds = seconds;
    } else {
        const float progress = static_cast<float>(
            std::clamp((seconds - transition.started_seconds) / kTransitionSeconds, 0.0, 1.0)
        );
        // Cubic ease-out moves quickly initially and settles with zero velocity at either endpoint.
        const float remaining = 1 - progress;
        const float eased = 1 - remaining * remaining * remaining;

        transition.value = transition.origin + (transition.target - transition.origin) * eased;

        // Each direction starts its own ease-out from the currently displayed value.
        if (transition.target != target) {
            transition.origin = transition.value;
            transition.target = target;
            transition.started_seconds = seconds;
        }
    }

    transition.previous_seconds = std::isfinite(seconds) ? seconds : -1.0;

    return transition.value;
}

std::optional<bool> hero_airborne(
    std::span<const std::uint8_t> ram, std::uint32_t hero, std::uint32_t air_frames
) {
    // Collision/ground-probe update clears air_frames on landing and
    // increments it while off the ground, including a zero-speed jump apex.
    // 0x30A instead flags particular mobys hit by the ground probe.
    const std::size_t offset = air_frames;

    // No hero, or a hero record whose counter lies past the end of RAM, gives no answer.
    if (!hero || hero > ram.size() || ram.size() - hero < offset + 2) {
        return {};
    }

    std::uint16_t airborne = 0;

    std::memcpy(&airborne, ram.data() + hero + offset, sizeof(airborne));
    // Three consecutive game updates reject brief loss of ground contact before tilting the map.
    constexpr std::uint16_t kMinimumAirFrames = 3;

    return airborne >= kMinimumAirFrames;
}

HeroShadowProjection hero_shadow_projection(
    renderer::Vec3 centre,
    renderer::Vec3 main_direction,
    float airborne_blend,
    const std::optional<renderer::Vec3>& gravity_centre
) {
    using namespace renderer;

    // Invalid interpolation inputs must not reach the shadow rasteriser as NaN matrices.
    if (!std::isfinite(airborne_blend)) {
        throw std::runtime_error("invalid hero shadow progress");
    }

    // Every coordinate of the centre must be finite.
    for (const float n : centre) {
        // A NaN or infinite coordinate would give a NaN matrix.
        if (!std::isfinite(n)) {
            throw std::runtime_error("invalid hero shadow centre");
        }
    }

    HeroShadowProjection result;

    if (gravity_centre) {
        const auto& planet = *gravity_centre;
        const Vec3 radial{centre[0] - planet[0], centre[1] - planet[1], centre[2] - planet[2]};
        const float length_squared = dot(radial, radial);

        if (std::isfinite(length_squared) && length_squared > 1e-8f) {
            result.receiver_up = normalize(radial);
        }
    }

    result.direction = ground_shadow_direction(main_direction, result.receiver_up);
    // Keep the map's up axis perpendicular to the plane of the transition.
    const Vec3 horizontal_up = cross(result.receiver_up, result.direction);
    const Vec3 reference = std::abs(result.direction[0]) > .95f ? Vec3{0, 1, 0} : Vec3{1, 0, 0};

    const Vec3 up = dot(horizontal_up, horizontal_up) > 1e-8f
                        ? normalize(horizontal_up)
                        : normalize(cross(reference, result.direction));
    const float blend = std::clamp(airborne_blend, 0.0f, 1.0f);

    for (unsigned axis = 0; axis < 3; ++axis) {
        result.direction[axis] =
            result.direction[axis] * (1 - blend) - result.receiver_up[axis] * blend;
    }

    result.direction = normalize(result.direction);
    result.matrix = local_shadow_projection({centre, result.direction, up, 4, 4, 72});

    return result;
}

renderer::Mat4 ship_shadow_projection(
    renderer::Vec3 centre, float radius, renderer::Vec3 direction
) {
    using namespace renderer;
    // The ship's map follows the light even when it shines up from below the hull.
    const float length_squared = dot(direction, direction);

    direction = std::isfinite(length_squared) && length_squared > 1e-8f ? normalize(direction)
                                                                        : Vec3{0, 0, -1};
    const Vec3 up = std::abs(direction[2]) > .95f ? Vec3{0, 1, 0} : Vec3{0, 0, 1};
    const float extent = std::max(4.f, radius * 1.25f);

    return local_shadow_projection({centre, direction, up, extent, extent, extent * 2 + 64});
}
}  // namespace openrac::scene
