// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mobys the port adds to a tick (moby_reader.h): the item or Infobot the hero picked up, and the
// mods' props.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

#include "game/common/frontend/moby_reader.h"
#include "polaris/features/scene/moby_pose.h"
#include "polaris/features/scene/pickup_preview.h"
#include "polaris/features/scene/preview_transform.h"

namespace openrac::frontend {

namespace {

// The addresses the port's own instances take, which no game moby has: a special item's actors, the
// Infobot, and each prop by its id.
constexpr std::uint32_t kSpecialPickup = 0xFFFFFD00u;
constexpr std::uint32_t kInfobot = 0xFFFFFE00u;
constexpr std::uint32_t kProps = 0xFFFFFF00u;

}  // namespace

void MobyReader::add_live(const scene::Instance& instance, std::uint32_t address, int joints) {
    m_live.push_back(instance);
    m_addresses.push_back(address);
    m_joints.push_back(joints);
}

void MobyReader::add_special_pickup() {
    // Only a presentation of a special item: it plays that item's clip at its anchor.
    if (!m_presenting_infobot || !m_infobot.special_item) {
        return;
    }

    const auto found = g->special_pickup_clips.find(m_infobot.special_item);

    // An item with no clip loaded draws nothing.
    if (found == g->special_pickup_clips.end()) {
        return;
    }

    const auto& clip = found->second;

    // Items 407, 37 and 1002 face the camera (assumed: their clips are made facing it).
    const bool face_camera = m_infobot.special_item == 407 || m_infobot.special_item == 37
                             || m_infobot.special_item == 1002;
    const float angle = m_infobot.yaw - (face_camera ? 0 : clip.yaw);
    auto anchor = renderer::identity();

    anchor[0] = anchor[5] = std::cos(angle);
    anchor[1] = std::sin(angle);
    anchor[4] = -anchor[1];

    // An item that faces the camera stands upright first.
    if (face_camera) {
        anchor = renderer::multiply(anchor, clip.upright);
    }

    // The anchor's place.
    for (int axis = 0; axis < 3; ++axis) {
        anchor[12 + axis] = m_infobot.position[axis];
    }

    std::uint32_t address = kSpecialPickup;

    // Each actor of the clip.
    for (const auto& actor : clip.actors) {
        add_actor(clip, actor, anchor, address++);
    }
}

void MobyReader::add_actor(
    const scene::SpecialClip& clip,
    const scene::SpecialActor& actor,
    const renderer::Mat4& anchor,
    std::uint32_t address
) {
    // The clip's frame for this time.
    const auto tick =
        std::min(std::size_t(std::max(0.0f, m_infobot.time) * clip.fps), actor.frames.size() - 1);
    const auto& frame = actor.frames[tick];
    renderer::Vec3 relative{};

    // The actor's place relative to the clip's origin, scaled.
    for (int axis = 0; axis < 3; ++axis) {
        relative[axis] = (frame.position[axis] - clip.origin[axis]) * m_infobot.scale;
    }

    scene::Instance instance;

    instance.model = actor.model;
    instance.matrix = renderer::multiply(
        anchor,
        renderer::multiply(
            renderer::translation(relative), renderer::scale(actor.scale * m_infobot.scale)
        )
    );

    // An actor with a pose takes palette slots for it.
    if (!frame.pose.empty()) {
        add_palette(instance, frame.pose);
    }

    instance.occlusion = scene::Pvs::kAlways;
    instance.moby_light = {0, 0, 0, 1};
    instance.gameplay_essential = true;
    add_live(instance, address, 0);
}

void MobyReader::add_infobot() {
    // A presentation of a special item is drawn by its clip (add_special_pickup).
    if (g->infobot_pickup_model < 0 || !m_presenting_infobot || m_infobot.special_item) {
        return;
    }

    const auto id = std::uint32_t(g->infobot_pickup_model);
    const auto& model = g->render.level.models[id];
    const auto& poses = g->infobot_pickup_poses;

    // No poses were loaded for the Infobot: it is not drawn.
    if (poses.empty()) {
        return;
    }

    scene::Instance bot;

    bot.model = id;
    auto anchor = renderer::identity();

    // The anchor's place.
    for (int axis = 0; axis < 3; ++axis) {
        anchor[12 + axis] = m_infobot.position[axis];
    }

    bot.matrix = scene::facing_preview(anchor, m_state.camera_position, m_state.forward, {0, 0, 1});
    const float scale = 1.2f * m_infobot.scale / std::max(model.max[2] - model.min[2], 0.001f);
    const renderer::Vec3 center{
        (model.min[0] + model.max[0]) * 0.5f, (model.min[1] + model.max[1]) * 0.5f, model.min[2]
    };

    // The scale and the centring move each of the three axis columns.
    for (int col = 0; col < 3; ++col) {
        // Each component of the column.
        for (int row = 0; row < 3; ++row) {
            bot.matrix[col * 4 + row] *= scale;
            bot.matrix[12 + row] -= bot.matrix[col * 4 + row] * center[col];
        }
    }

    // Open the display. Reverse the same poses to close;
    // the presentation's world anchor never moves or flies away.
    const auto frame =
        std::size_t(std::clamp(m_infobot.openness, 0.0f, 1.0f) * float(poses.size() - 1));
    auto pose = poses[frame];
    const auto root = renderer::inverse_affine(pose[0]).value_or(renderer::identity());

    // Each joint is made relative to the root joint.
    for (auto& joint : pose) {
        joint = renderer::multiply(root, joint);
    }

    add_palette(bot, pose);
    bot.occlusion = scene::Pvs::kAlways;
    bot.moby_light = {0, 0, 0, 1};
    // Native class 750 uses glow RGB 0x8C8C8C. These unlit packets
    // contain the cyan eye/chest textures; zero makes them black.
    bot.moby_ambient[3] = float(0x8C8C8C) + 1.0f;
    bot.gameplay_essential = true;
    add_live(bot, kInfobot, 0);
}

void MobyReader::add_props() {
    // Each prop a mod drew this tick.
    for (const mods::PropDraw& prop : mods::props_drawn()) {
        add_prop(prop);
    }
}

void MobyReader::add_prop(const mods::PropDraw& prop) {
    const auto model =
        std::ranges::find(g->prop_models, prop.mesh, [](const auto& held) { return held.first; });

    // A prop whose mesh is not loaded is not drawn.
    if (model == g->prop_models.end()) {
        return;
    }

    renderer::Mat4 place = prop.matrix;

    // Fixed to a moby's joint (interface 1.18, prop_attach): the prop's offset is from there.
    if (prop.attached_moby != 0) {
        const auto joint = joint_place(prop);

        // A prop fixed to a moby not drawn this tick is not drawn either.
        if (!joint) {
            return;
        }

        place = renderer::multiply(*joint, prop.matrix);
        mods::prop_placed(prop.id, place);  // where the mod's prop_frame finds it
    }

    scene::Instance instance{model->second, place, prop.tint};

    instance.moby_light = {0.0f, 0.0f, 0.0f, 1.0f};
    instance.occlusion = scene::Pvs::kAlways;
    instance.blend = prop.blend;
    const int joints = pose_prop(prop, instance);

    // A prop casts the hero's kind of shadow (a board under his feet goes with his), but a glow or
    // a spark, drawn with the mobys' blended groups, casts none.
    if (instance.blend == 0) {
        instance.hero_shadow_caster = openrac_game_has_level(g->loaded);
        cast_prop_shadow(instance.model, place);
    }

    add_live(instance, kProps + static_cast<std::uint32_t>(prop.id), joints);
}

std::optional<renderer::Mat4> MobyReader::joint_place(const mods::PropDraw& prop) const {
    const auto moby =
        std::ranges::find(m_state.mobys, prop.attached_moby, &host::LiveMoby::address);

    // Only a moby that is drawn has the place.
    if (moby == m_state.mobys.end()
        || std::ranges::find(m_addresses, moby->address) == m_addresses.end()) {
        return std::nullopt;
    }

    const auto pose = scene::moby_pose_matrices(m_ram, moby->address);

    // A joint the moby's pose does not have leaves the prop out.
    if (prop.attached_joint < 0 || static_cast<std::size_t>(prop.attached_joint) >= pose.size()) {
        return std::nullopt;
    }

    // Its rows are the images of the joint's axes, then its place in packed units.
    const auto& f = pose[static_cast<std::size_t>(prop.attached_joint)];

    const renderer::Mat4 joint{
        f[0][0],
        f[0][1],
        f[0][2],
        0.0f,
        f[1][0],
        f[1][1],
        f[1][2],
        0.0f,
        f[2][0],
        f[2][1],
        f[2][2],
        0.0f,
        f[3][0] / 1024.0f,
        f[3][1] / 1024.0f,
        f[3][2] / 1024.0f,
        1.0f,
    };
    // The joint's frame in the world, its axes made unit again: the moby's own scale
    // (Ratchet's is about 0.15) stays out, so the offset and the prop's mesh are in the
    // game's units.
    renderer::Mat4 frame = renderer::multiply(moby->matrix, joint);

    // Each of the three axis columns is made unit length.
    for (int c = 0; c < 3; ++c) {
        const float* axis = &frame[4 * static_cast<std::size_t>(c)];

        const float length = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);

        // A collapsed axis (shorter than 1e-6) is left as it is rather than divided by
        // nothing.
        if (length > 1e-6f) {
            // The axis's three components.
            for (int r = 0; r < 3; ++r) {
                frame[4 * static_cast<std::size_t>(c) + static_cast<std::size_t>(r)] /= length;
            }
        }
    }

    return frame;
}

// A skin the mod gave the prop (interface 1.33): the mesh's joints, one matrix each in the scene's
// palette, in the mesh's own coordinates as mesh.vert applies them, a joint the mod left out as it
// is stored (identity). A mesh with no skin takes none.
int MobyReader::pose_prop(const mods::PropDraw& prop, scene::Instance& instance) {
    int joints = 0;

    // A skin is applied only to a mesh the level has loaded.
    if (prop.skin && instance.model < g->render.level.models.size()) {
        joints = g->render.level.models[instance.model].joints;
    }

    // A skinned mesh takes its palette slots: the mod's matrices, then identity for joints
    // the mod left out.
    if (joints > 0) {
        instance.palette = static_cast<int>(m_palette.size());
        const auto& skin = *prop.skin;

        const scene::LevelScene::JointColumns stored{
            1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1
        };

        // One matrix for each of the mesh's joints.
        for (std::size_t j = 0; j < static_cast<std::size_t>(joints); ++j) {
            m_palette.push_back(j < skin.size() ? skin[j] : stored);
        }
    } else if (prop.animation >= 0) {
        // A prop playing an animation takes its rig's pose instead.
        // A skinned prop in its animation (prop_animate): its palette after the mobys'.
        const auto rig = std::find_if(g->prop_rigs.begin(), g->prop_rigs.end(), [&](const auto& r) {
            return r.first == prop.mesh;
        });

        // A mesh with no rig of its own plays nothing.
        if (rig != g->prop_rigs.end()) {
            const auto pose =
                scene::prop_rig_palette(rig->second, prop.animation, prop.seconds, prop.loop);

            // An animation with no pose at this time leaves the prop unskinned.
            if (!pose.empty()) {
                add_palette(instance, pose);
                joints = static_cast<int>(pose.size());
            }
        }
    }

    return joints;
}

// While the game draws the hero's shadow: one capsule along the mesh's longer side, half its shorter
// side thick. In the Enhanced shadow map a prop casts as his equipment does.
void MobyReader::cast_prop_shadow(std::uint32_t model, const renderer::Mat4& place) {
    // Only while he has a shadow, and only for a mesh the level has loaded.
    if (m_shadow_moby == 0 || model >= g->render.level.models.size()) {
        return;
    }

    const scene::Model& mesh = g->render.level.models[model];

    const renderer::Vec3 size{
        mesh.max[0] - mesh.min[0], mesh.max[1] - mesh.min[1], mesh.max[2] - mesh.min[2]
    };
    // The mesh's up is its shortest side; the capsule runs along the longest.
    int along = 0;

    // The longest of the three sides.
    for (int k = 1; k < 3; ++k) {
        along = size[k] > size[along] ? k : along;
    }

    int up = along == 0 ? 1 : 0;

    // The shortest of the other two sides.
    for (int k = 0; k < 3; ++k) {
        up = k != along && size[k] < size[up] ? k : up;
    }

    const int across = 3 - along - up;
    renderer::Vec3 a{};
    renderer::Vec3 b{};

    // Both ends start at the mesh's centre.
    for (int k = 0; k < 3; ++k) {
        a[k] = b[k] = 0.5f * (mesh.min[k] + mesh.max[k]);
    }

    const float radius = 0.5f * size[across];

    a[along] = mesh.min[along] + radius;
    b[along] = mesh.max[along] - radius;
    renderer::ShadowCapsule capsule;

    capsule.a = renderer::transform_point(place, a);
    capsule.b = renderer::transform_point(place, b);
    // The matrix's scale along the side the radius was measured on.
    const renderer::Vec3 o = renderer::transform_point(place, renderer::Vec3{});
    renderer::Vec3 unit{};

    unit[across] = 1.0f;
    const renderer::Vec3 u = renderer::transform_point(place, unit);

    const float scale = std::sqrt(
        (u[0] - o[0]) * (u[0] - o[0]) + (u[1] - o[1]) * (u[1] - o[1])
        + (u[2] - o[2]) * (u[2] - o[2])
    );
    capsule.radius_a = capsule.radius_b = radius * scale;
    capsule.segments_a = capsule.segments_b = 8;
    m_shadows.push_back(capsule);
}

}  // namespace openrac::frontend
