// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Moby shadows of moby_shadow.h: the per-frame state as each game's MobyProc works it out, and
// the class's proxies posed by the moby's joints.

#include "scene/moby_shadow.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "assets/geometry/moby_shadow.h"
#include "scene/moby_pose.h"

namespace openrac::scene {
MobyShadowState moby_shadow_state(
    std::span<const std::uint8_t> ram,
    std::uint32_t moby,
    std::uint32_t directions,
    const renderer::Mat4& view
) {
    MobyShadowState state;

    // The fields read below lie in the record's first 0x100 bytes; a record past RAM casts none.
    if (moby > ram.size() || ram.size() - moby < 0x100) {
        return state;
    }

    // Reads a value of type T at `at`, or a zero one when it does not fit in RAM.
    auto read = [&]<typename T>(std::uint32_t at) {
        T value{};

        // A read past the end of RAM leaves the zero value.
        if (at <= ram.size() && ram.size() - at >= sizeof(T)) {
            std::memcpy(&value, ram.data() + at, sizeof(T));
        }

        return value;
    };
    const auto mode = read.template operator()<std::uint16_t>(moby + 0x34);

    // A shadow needs mode bit 0x400 and neither of the bits in 0x801 (seen in game code: MobyProc).
    if (!(mode & 0x400) || (mode & 0x801)) {
        return state;
    }

    state.direction_index = ram[moby + 0xbd];

    // MobyProc copies four direction vectors into its scratch work area.
    if (state.direction_index >= 4 || directions > ram.size() || ram.size() - directions < 64) {
        return state;
    }

    const auto direction =
        read.template operator()<renderer::Vec3>(directions + state.direction_index * 16);
    const float length2 = renderer::dot(direction, direction);

    // A zero, non-finite or level-or-upward direction cannot cast onto the ground below.
    if (!std::isfinite(length2) || length2 < 1e-8f || !std::isfinite(direction[2])
        || direction[2] >= -1e-5f) {
        return state;
    }

    state.heights = {
        read.template operator()<float>(moby + 0x84), read.template operator()<float>(moby + 0x88)
    };

    // The slab must be finite, above zero and the right way up.
    if (!std::isfinite(state.heights[0]) || !std::isfinite(state.heights[1])
        || state.heights[1] <= 0 || state.heights[1] <= state.heights[0]) {
        return state;
    }

    auto centre = read.template operator()<renderer::Vec3>(moby);

    // The record's bounding-sphere centre is in 1/1024 units.
    for (auto& x : centre) {
        x /= 1024.0f;
    }

    const float middle = (state.heights[0] + state.heights[1]) * 0.5f;
    const float t = (middle - centre[2]) / direction[2];

    // Move the centre along the cast direction onto the slab.
    for (int i = 0; i < 3; ++i) {
        centre[i] += direction[i] * t;
    }

    const float radius = read.template operator()<float>(moby + 0xc) / 1024.0f
                         + (state.heights[1] - state.heights[0]) * 0.5f;
    const float far_depth = (-renderer::transform_point(view, centre)[2] + radius) * 1024.0f;

    // A non-finite or absurdly far depth or a bad radius gives no usable fade.
    if (!std::isfinite(far_depth) || std::fabs(far_depth) > 1e8f || !std::isfinite(radius)
        || radius < 0) {
        return state;
    }

    // Retail truncates to integer, halves the distance remaining, caps at 0x1000,
    // then scales joint-local proxy coordinates (not the darkness).
    const int remaining =
        (static_cast<int>(ram[moby + 0x7f]) * 1024 - static_cast<int>(far_depth)) / 2;
    state.scale = static_cast<float>(std::clamp(remaining, 0, 4096)) / 4096.0f;
    state.extrusion = renderer::normalize(direction);

    // The shadow volume is extruded 1000 units along the direction.
    for (auto& x : state.extrusion) {
        x *= 1000.0f;
    }

    state.enabled = state.scale > 0;

    return state;
}

MobyShadowState moby_shadow_state_on_axis(
    std::span<const std::uint8_t> ram,
    std::uint32_t moby,
    std::uint32_t directions,
    const renderer::Mat4& view
) {
    MobyShadowState state;

    // The fields read below lie in the record's first 0x100 bytes; a record past RAM casts none.
    if (moby > ram.size() || ram.size() - moby < 0x100) {
        return state;
    }

    // Reads a value of type T at `at`, or a zero one when it does not fit in RAM.
    auto read = [&]<typename T>(std::uint32_t at) {
        T value{};

        // A read past the end of RAM leaves the zero value.
        if (at <= ram.size() && ram.size() - at >= sizeof(T)) {
            std::memcpy(&value, ram.data() + at, sizeof(T));
        }

        return value;
    };
    // MobyProc queues a shadow only with mode bit 0x400 and a nonzero half thickness (the word).
    const auto mode = read.template operator()<std::uint16_t>(moby + 0x34);

    // Bits 0x81 of the mode also keep the shadow off (seen in game code: MobyProc).
    if (!(mode & 0x400) || (mode & 0x81)
        || read.template operator()<std::uint32_t>(moby + 0x74) == 0) {
        return state;
    }

    const auto up = read.template operator()<renderer::Vec3>(moby + 0xe0);
    const auto position = read.template operator()<renderer::Vec3>(moby + 0x10);
    const float offset = read.template operator()<float>(moby + 0x70);
    const float half = read.template operator()<float>(moby + 0x74);
    const auto index = static_cast<std::int8_t>(ram[moby + 0xbd]);
    renderer::Vec3 direction{};

    // A negative index casts down the moby's own up axis.
    if (index < 0) {
        direction = {-up[0], -up[1], -up[2]};
    } else if (index < 4 && directions <= ram.size() && ram.size() - directions >= 64) {
        // Indices 0 to 3 pick one of the four shadow directions, 16 bytes each.
        direction = read.template operator()<renderer::Vec3>(directions + index * 16);
    } else {
        // Any other index, or a table that does not fit in RAM, casts no shadow.
        return state;
    }

    state.direction_index = static_cast<std::uint8_t>(index < 0 ? 3 : index);
    const float length2 = renderer::dot(direction, direction);
    const float across = renderer::dot(direction, up);

    // The direction must point down and cross the slab, the slab must have thickness, and the
    // moby's up axis must be closer to vertical than to level.
    if (!std::isfinite(length2) || length2 < 1e-8f || !std::isfinite(direction[2])
        || direction[2] >= -1e-5f || !std::isfinite(across) || std::fabs(across) < 1e-6f
        || !std::isfinite(half) || !std::isfinite(offset) || half <= 0
        || !(std::fabs(up[2]) > 0.5f)) {
        return state;
    }

    // The bounding sphere's centre cast along the direction onto the plane through the position
    // +0x70 along the up axis (VU0 Q division, 0x2A6060).
    auto centre = read.template operator()<renderer::Vec3>(moby);

    // The record's bounding-sphere centre is in 1/1024 units.
    for (auto& x : centre) {
        x /= 1024.0f;
    }

    const float depth = renderer::dot(up, position) + offset;
    const float t = (depth - renderer::dot(up, centre)) / across;

    // Move the centre along the cast direction onto the slab.
    for (int i = 0; i < 3; ++i) {
        centre[i] += direction[i] * t;
    }

    // func_002DFBB0's clip planes, up . p = depth -+ half, as world z at the cast centre.
    const float sideways = up[0] * centre[0] + up[1] * centre[1];
    const float a = (depth - half - sideways) / up[2];
    const float b = (depth + half - sideways) / up[2];

    state.heights = {std::min(a, b), std::max(a, b)};
    // The fade: (byte +0x6F * 1024 - the cast centre's view depth * 1024) / 2, truncated (vftoi0,
    // dsra32 1), at most 0x1000; MobyProc's +0x31 test keeps beyond-range mobys out.
    const float view_depth = -renderer::transform_point(view, centre)[2] * 1024.0f;

    // A non-finite or absurdly far depth gives no usable fade.
    if (!std::isfinite(view_depth) || std::fabs(view_depth) > 1e8f) {
        return state;
    }

    const int remaining =
        static_cast<int>(static_cast<float>(ram[moby + 0x6f]) * 1024.0f - view_depth) >> 1;
    state.scale = static_cast<float>(std::clamp(remaining, 0, 4096)) / 4096.0f;
    state.extrusion = renderer::normalize(direction);

    // The shadow volume is extruded 1000 units along the direction.
    for (auto& x : state.extrusion) {
        x *= 1000.0f;
    }

    state.enabled = state.scale > 0;

    return state;
}

std::vector<renderer::ShadowCapsule> moby_shadows(
    std::span<const std::uint8_t> ram,
    std::uint32_t moby,
    const renderer::Mat4& model,
    float proxy_scale,
    const AnimKeys* keys
) {
    std::vector<renderer::ShadowCapsule> out;

    // A scale outside (0, 1], or a record whose class pointer is past RAM, gives no proxies.
    if (!std::isfinite(proxy_scale) || proxy_scale <= 0 || proxy_scale > 1 || moby > ram.size()
        || ram.size() - moby < 0x28) {
        return out;
    }

    // Reads a pointer at `at` with its top bits masked off, or 0 when it does not fit in RAM.
    const auto word = [&](std::uint32_t at) {
        std::uint32_t value = 0;

        // A read past the end of RAM leaves 0.
        if (at <= ram.size() && ram.size() - at >= 4) {
            std::memcpy(&value, ram.data() + at, 4);
        }

        return value & 0x01ffffffu;
    };
    const auto cls = word(moby + 0x24);

    // A missing class, or one whose header does not fit in RAM, has nothing to read.
    if (!cls || cls > ram.size() || ram.size() - cls < 0x48) {
        return out;
    }

    const auto size = static_cast<std::uint32_t>(ram[cls + 0xf]) * 16u;
    const auto skeleton = word(cls + 0x14);

    // The proxy block sits right before the skeleton, so it must have a size and fit below it.
    if (!size || skeleton < size || skeleton > ram.size()) {
        return out;
    }

    const auto pose = keys ? moby_pose_matrices(ram, moby, *keys) : moby_pose_matrices(ram, moby);

    // A moby with no pose this frame has no joints to place the proxies on.
    if (pose.empty()) {
        return out;
    }

    // A block that does not parse leaves the list empty.
    try {
        const auto block =
            assets::rac1::parse_shadow_block(assets::ByteView(ram).sub(skeleton - size, size));
        // Places proxy point `p` (x, y, z, radius) on `joint` in world space; false when the
        // pose has no such joint.
        const auto endpoint = [&](int joint,
                                  const std::array<float, 4>& p,
                                  renderer::Vec3& centre,
                                  float& radius) {
            // A joint index past the pose has no matrix.
            if (joint < 0 || static_cast<std::size_t>(joint) >= pose.size()) {
                return false;
            }

            // Proxies are joint-local, so use P_j rather than the mesh palette
            // P_j * inverse_bind. Packed translations and proxy points use 1/1024 units.
            renderer::Mat4 local = renderer::identity();

            // Each column of the joint's matrix goes into the local matrix.
            for (int col = 0; col < 4; ++col) {
                // Copy the joint's 3x4 matrix, scaling only the translation column.
                for (int row = 0; row < 3; ++row) {
                    local[4 * col + row] = pose[static_cast<std::size_t>(joint)][col][row]
                                           / (col == 3 ? 1024.0f : 1.0f);
                }
            }

            // Shrink the whole joint matrix, translation too, by the distance fade.
            for (int col = 0; col < 4; ++col) {
                // Rows 0 to 2 of each column; the bottom row stays as it is.
                for (int row = 0; row < 3; ++row) {
                    local[4 * col + row] *= proxy_scale;
                }
            }

            const auto world = renderer::multiply(model, local);

            centre =
                renderer::transform_point(world, {p[0] / 1024.0f, p[1] / 1024.0f, p[2] / 1024.0f});
            float scale = 0;

            // The radius grows by the largest scale of the three axes.
            for (int col = 0; col < 3; ++col) {
                const renderer::Vec3 axis{world[4 * col], world[4 * col + 1], world[4 * col + 2]};

                scale = std::max(scale, std::sqrt(renderer::dot(axis, axis)));
            }

            radius = p[3] * scale / 1024.0f;
            return true;
        };

        // Each sphere or capsule becomes one capsule; a sphere has both ends at one point.
        for (const auto& primitive : block.primitives) {
            renderer::ShadowCapsule c;

            // A sphere is a capsule of zero length.
            if (const auto* s = std::get_if<assets::rac1::ShadowSphere>(&primitive)) {
                // A sphere on a joint the pose lacks is left out.
                if (!endpoint(s->joint, s->centre, c.a, c.radius_a)) {
                    continue;
                }

                c.b = c.a;
                c.radius_b = c.radius_a;
                c.segments_a = c.segments_b = s->segments;
            } else {
                // A capsule's two ends each sit on a joint of their own.
                const auto& capsule = std::get<assets::rac1::ShadowCapsule>(primitive);

                // A capsule with either end on a joint the pose lacks is left out.
                if (!endpoint(capsule.joints[0], capsule.a, c.a, c.radius_a)
                    || !endpoint(capsule.joints[1], capsule.b, c.b, c.radius_b)) {
                    continue;
                }

                c.segments_a = capsule.segments[0];
                c.segments_b = capsule.segments[1];
            }

            out.push_back(c);
        }
    } catch (const assets::AssetError&) {
        // A loading frame or a class without a complete proxy block.
    }

    return out;
}
}  // namespace openrac::scene
