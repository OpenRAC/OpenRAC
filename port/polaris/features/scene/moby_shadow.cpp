// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Moby shadows of moby_shadow.h: the per-frame state as each game's MobyProc works it out, and
// the class's proxies posed by the moby's joints.

#include "polaris/features/scene/moby_shadow.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>

#include "assets/geometry/moby_shadow.h"
#include "polaris/features/scene/moby_pose.h"

namespace openrac::scene {
namespace {

// Returns the value of type T at `at` in `ram`, or a zero one when it does not fit in RAM.
template <typename T>
T read_ram(std::span<const std::uint8_t> ram, std::uint32_t at) {
    T value{};

    // A read past the end of RAM leaves the zero value.
    if (at <= ram.size() && ram.size() - at >= sizeof(T)) {
        std::memcpy(&value, ram.data() + at, sizeof(T));
    }

    return value;
}

// Returns the centre of the bounding sphere of the moby record at `moby`, in world units.
renderer::Vec3 sphere_centre(std::span<const std::uint8_t> ram, std::uint32_t moby) {
    auto centre = read_ram<renderer::Vec3>(ram, moby);

    // The record's bounding-sphere centre is in 1/1024 units.
    for (auto& x : centre) {
        x /= 1024.0f;
    }

    return centre;
}

// Moves `centre` `t` times `direction` along the cast direction.
void move_along(renderer::Vec3& centre, renderer::Vec3 direction, float t) {
    // Move the centre along the cast direction onto the slab.
    for (int i = 0; i < 3; ++i) {
        centre[i] += direction[i] * t;
    }
}

// Sets `state`'s extrusion along `direction` and turns it on when its fade scale is above 0.
void extrude(MobyShadowState& state, renderer::Vec3 direction) {
    state.extrusion = renderer::normalize(direction);

    // The shadow volume is extruded 1000 units along the direction.
    for (auto& x : state.extrusion) {
        x *= 1000.0f;
    }

    state.enabled = state.scale > 0;
}

// True when the moby record at `moby` lies in RAM with the 0x100 bytes read from it, and its mode
// asks for a shadow: bit 0x400 set and none of `blocking` (seen in game code: MobyProc).
bool record_casts(std::span<const std::uint8_t> ram, std::uint32_t moby, std::uint16_t blocking) {
    // The fields read lie in the record's first 0x100 bytes; a record past RAM casts none.
    if (moby > ram.size() || ram.size() - moby < 0x100) {
        return false;
    }

    const auto mode = read_ram<std::uint16_t>(ram, moby + 0x34);

    return (mode & 0x400) != 0 && (mode & blocking) == 0;
}

// Returns the world z range at `centre` between func_002DFBB0's clip planes, up . p = depth -+
// half, lowest first.
std::array<float, 2> clip_heights(
    renderer::Vec3 up, renderer::Vec3 centre, float depth, float half
) {
    const float sideways = up[0] * centre[0] + up[1] * centre[1];
    const float a = (depth - half - sideways) / up[2];
    const float b = (depth + half - sideways) / up[2];

    return {std::min(a, b), std::max(a, b)};
}

// Returns the cast direction a shadow of `index` takes on the axis path: down the moby's `up`
// axis for a negative index, the entry of the four-direction table at `directions` for 0 to 3.
// Empty for any other index, or a table that does not fit in RAM.
std::optional<renderer::Vec3> axis_direction(
    std::span<const std::uint8_t> ram,
    std::uint32_t directions,
    std::int8_t index,
    renderer::Vec3 up
) {
    // A negative index casts down the moby's own up axis.
    if (index < 0) {
        return renderer::Vec3{-up[0], -up[1], -up[2]};
    }

    // Indices 0 to 3 pick one of the four shadow directions, 16 bytes each.
    if (index < 4 && directions <= ram.size() && ram.size() - directions >= 64) {
        return read_ram<renderer::Vec3>(ram, directions + index * 16);
    }

    // Any other index, or a table that does not fit in RAM, casts no shadow.
    return std::nullopt;
}

// Returns the shadow block of `size` bytes that ends at `skeleton`, or nothing when it does not
// parse (a loading frame, or a class without a complete proxy block).
std::optional<assets::rac1::ShadowBlock> read_shadow_block(
    std::span<const std::uint8_t> ram, std::uint32_t skeleton, std::uint32_t size
) {
    // A block that does not parse gives no proxies.
    try {
        return assets::rac1::parse_shadow_block(assets::ByteView(ram).sub(skeleton - size, size));
    } catch (const assets::AssetError&) {
        return std::nullopt;
    }
}

// What places a proxy point on a joint: the moby's pose, its model matrix and the distance fade.
struct ProxyFrame {
    const std::vector<assets::rac1::JointMatrix>& pose;  // The moby's joints this frame.
    const renderer::Mat4& model;                         // The moby's model matrix.
    float proxy_scale;                                   // The distance fade, in (0, 1].
};

// Places proxy point `p` (x, y, z, radius) on `joint` in world space, writing `centre` and
// `radius`. False when the pose has no such joint.
bool place_endpoint(
    const ProxyFrame& frame,
    int joint,
    const std::array<float, 4>& p,
    renderer::Vec3& centre,
    float& radius
) {
    // A joint index past the pose has no matrix.
    if (joint < 0 || static_cast<std::size_t>(joint) >= frame.pose.size()) {
        return false;
    }

    // Proxies are joint-local, so use P_j rather than the mesh palette
    // P_j * inverse_bind. Packed translations and proxy points use 1/1024 units.
    renderer::Mat4 local = renderer::identity();

    // Each column of the joint's matrix goes into the local matrix.
    for (std::size_t col = 0; col < 4; ++col) {
        // Copy the joint's 3x4 matrix, scaling only the translation column.
        for (std::size_t row = 0; row < 3; ++row) {
            local[(4 * col) + row] =
                frame.pose[static_cast<std::size_t>(joint)][col][row] / (col == 3 ? 1024.0f : 1.0f);
        }
    }

    // Shrink the whole joint matrix, translation too, by the distance fade.
    for (std::size_t col = 0; col < 4; ++col) {
        // Rows 0 to 2 of each column; the bottom row stays as it is.
        for (std::size_t row = 0; row < 3; ++row) {
            local[(4 * col) + row] *= frame.proxy_scale;
        }
    }

    const auto world = renderer::multiply(frame.model, local);

    centre = renderer::transform_point(world, {p[0] / 1024.0f, p[1] / 1024.0f, p[2] / 1024.0f});
    float scale = 0;

    // The radius grows by the largest scale of the three axes.
    for (std::size_t col = 0; col < 3; ++col) {
        const renderer::Vec3 axis{world[4 * col], world[(4 * col) + 1], world[(4 * col) + 2]};

        scale = std::max(scale, std::sqrt(renderer::dot(axis, axis)));
    }

    radius = p[3] * scale / 1024.0f;

    return true;
}

// Appends to `out` one capsule for each sphere or capsule of `block` placed on the pose of
// `frame`; a sphere has both ends at one point. A primitive on a joint the pose lacks is left out.
void add_capsules(
    const assets::rac1::ShadowBlock& block,
    const ProxyFrame& frame,
    std::vector<renderer::ShadowCapsule>& out
) {
    // Each sphere or capsule becomes one capsule; a sphere has both ends at one point.
    for (const auto& primitive : block.primitives) {
        renderer::ShadowCapsule c;

        // A sphere is a capsule of zero length.
        if (const auto* s = std::get_if<assets::rac1::ShadowSphere>(&primitive)) {
            // A sphere on a joint the pose lacks is left out.
            if (!place_endpoint(frame, s->joint, s->centre, c.a, c.radius_a)) {
                continue;
            }

            c.b = c.a;
            c.radius_b = c.radius_a;
            c.segments_a = c.segments_b = s->segments;
        } else {
            // A capsule's two ends each sit on a joint of their own.
            const auto& capsule = std::get<assets::rac1::ShadowCapsule>(primitive);

            // A capsule with either end on a joint the pose lacks is left out.
            if (!place_endpoint(frame, capsule.joints[0], capsule.a, c.a, c.radius_a)
                || !place_endpoint(frame, capsule.joints[1], capsule.b, c.b, c.radius_b)) {
                continue;
            }

            c.segments_a = capsule.segments[0];
            c.segments_b = capsule.segments[1];
        }

        out.push_back(c);
    }
}

}  // namespace

MobyShadowState moby_shadow_state(
    std::span<const std::uint8_t> ram,
    std::uint32_t moby,
    std::uint32_t directions,
    const renderer::Mat4& view
) {
    MobyShadowState state;

    // A shadow needs mode bit 0x400 and neither of the bits in 0x801 (seen in game code: MobyProc).
    if (!record_casts(ram, moby, 0x801)) {
        return state;
    }

    state.direction_index = ram[moby + 0xbd];

    // MobyProc copies four direction vectors into its scratch work area.
    if (state.direction_index >= 4 || directions > ram.size() || ram.size() - directions < 64) {
        return state;
    }

    const auto direction = read_ram<renderer::Vec3>(ram, directions + state.direction_index * 16);
    const float length2 = renderer::dot(direction, direction);

    // A zero, non-finite or level-or-upward direction cannot cast onto the ground below.
    if (!std::isfinite(length2) || length2 < 1e-8f || !std::isfinite(direction[2])
        || direction[2] >= -1e-5f) {
        return state;
    }

    state.heights = {read_ram<float>(ram, moby + 0x84), read_ram<float>(ram, moby + 0x88)};

    // The slab must be finite, above zero and the right way up.
    if (!std::isfinite(state.heights[0]) || !std::isfinite(state.heights[1])
        || state.heights[1] <= 0 || state.heights[1] <= state.heights[0]) {
        return state;
    }

    auto centre = sphere_centre(ram, moby);
    const float middle = (state.heights[0] + state.heights[1]) * 0.5f;

    move_along(centre, direction, (middle - centre[2]) / direction[2]);
    const float radius =
        read_ram<float>(ram, moby + 0xc) / 1024.0f + (state.heights[1] - state.heights[0]) * 0.5f;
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
    extrude(state, direction);

    return state;
}

MobyShadowState moby_shadow_state_on_axis(
    std::span<const std::uint8_t> ram,
    std::uint32_t moby,
    std::uint32_t directions,
    const renderer::Mat4& view
) {
    MobyShadowState state;

    // MobyProc queues a shadow only with mode bit 0x400 and a nonzero half thickness (the word);
    // bits 0x81 of the mode also keep the shadow off (seen in game code: MobyProc).
    if (!record_casts(ram, moby, 0x81) || read_ram<std::uint32_t>(ram, moby + 0x74) == 0) {
        return state;
    }

    const auto up = read_ram<renderer::Vec3>(ram, moby + 0xe0);
    const auto position = read_ram<renderer::Vec3>(ram, moby + 0x10);
    const float offset = read_ram<float>(ram, moby + 0x70);
    const float half = read_ram<float>(ram, moby + 0x74);
    const auto index = static_cast<std::int8_t>(ram[moby + 0xbd]);
    const auto picked = axis_direction(ram, directions, index, up);

    // An index with no direction casts no shadow.
    if (!picked) {
        return state;
    }

    const renderer::Vec3 direction = *picked;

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
    auto centre = sphere_centre(ram, moby);
    const float depth = renderer::dot(up, position) + offset;

    move_along(centre, direction, (depth - renderer::dot(up, centre)) / across);
    // func_002DFBB0's clip planes, up . p = depth -+ half, as world z at the cast centre.
    state.heights = clip_heights(up, centre, depth, half);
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
    extrude(state, direction);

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

    const auto block = read_shadow_block(ram, skeleton, size);

    // A block that does not parse leaves the list empty.
    if (block) {
        add_capsules(*block, {pose, model, proxy_scale}, out);
    }

    return out;
}
}  // namespace openrac::scene
