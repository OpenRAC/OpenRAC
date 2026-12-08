// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The prop rig's reader and poser for prop_rig.h: reads the nodes, skins and animations of a .glb
// with cgltf, and samples them into a skinning palette. Morph-weight channels are left out.

#include "scene/prop_rig.h"

#include <algorithm>
#include <cgltf.h>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>

#include "renderer/math.h"

namespace openrac::scene {

namespace {

using Mat4 = std::array<float, 16>;
using Quat = std::array<float, 4>;

// Returns the index of `node` in the file's node array, or -1 for none.
int node_index(const cgltf_data* data, const cgltf_node* node) {
    return node == nullptr ? -1 : static_cast<int>(node - data->nodes);
}

// As load_model numbers a skin's joints.
int joint_number(const cgltf_node* joint, int index) {
    // A joint named joint_NNN takes NNN as its number; any other takes its index in the skin.
    if (joint != nullptr && joint->name != nullptr && std::strncmp(joint->name, "joint_", 6) == 0) {
        return std::clamp(std::atoi(joint->name + 6), 0, 255);
    }

    return std::clamp(index, 0, 255);
}

// Returns a node's local matrix (column-major) from its scale, rotation and translation.
Mat4 compose(const PropRig::Node& n) {
    const float x = n.rotation[0];
    const float y = n.rotation[1];
    const float z = n.rotation[2];
    const float w = n.rotation[3];

    const float r[9] = {
        1 - 2 * (y * y + z * z),
        2 * (x * y + z * w),
        2 * (x * z - y * w),
        2 * (x * y - z * w),
        1 - 2 * (x * x + z * z),
        2 * (y * z + x * w),
        2 * (x * z + y * w),
        2 * (y * z - x * w),
        1 - 2 * (x * x + y * y),
    };
    Mat4 m{};

    // Each of the three basis columns is the rotation's column scaled by that axis's scale.
    for (std::size_t c = 0; c < 3; ++c) {
        // The three rows of this column.
        for (std::size_t k = 0; k < 3; ++k) {
            m[(4 * c) + k] = r[(3 * c) + k] * n.scale[c];
        }
    }

    m[12] = n.translation[0];
    m[13] = n.translation[1];
    m[14] = n.translation[2];
    m[15] = 1.0f;

    return m;
}

// Returns `q` scaled to unit length; a zero quaternion comes back as it was.
Quat normalized(Quat q) {
    const float length = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);

    // A zero quaternion has no direction to keep, so it is left alone.
    if (length > 0.0f) {
        // Divide each of the four parts by the length.
        for (float& v : q) {
            v /= length;
        }
    }

    return q;
}

// Returns the spherical blend from `a` to `b` at `t` (0 to 1), along the shorter arc.
Quat slerp(Quat a, Quat b, float t) {
    float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];

    // A negative dot means `b` is on the far side: flip it so the blend takes the shorter way.
    if (dot < 0.0f) {
        dot = -dot;

        // Negate each part of `b`; it is the same rotation.
        for (float& v : b) {
            v = -v;
        }
    }

    // Nearly the same rotation: sin(theta) is too small to divide by, so blend linearly instead.
    if (dot > 0.9995f) {
        Quat out{};

        // Linear blend of each part.
        for (std::size_t i = 0; i < 4; ++i) {
            out[i] = a[i] + (b[i] - a[i]) * t;
        }

        return normalized(out);
    }

    const float theta = std::acos(dot);
    const float s = std::sin(theta);
    const float wa = std::sin((1.0f - t) * theta) / s;
    const float wb = std::sin(t * theta) / s;

    return {
        wa * a[0] + wb * b[0], wa * a[1] + wb * b[1], wa * a[2] + wb * b[2], wa * a[3] + wb * b[3]
    };
}

// Where a time falls between two keys: its fraction of the way, and the keys' span in seconds.
struct KeySpan {
    std::size_t key = 0;  // The key at or before the time.
    float t = 0.0f;       // The fraction of the way from the key to the next, 0 to 1.
    float span = 0.0f;    // The seconds between the two keys.
};

// Returns where `time` falls between two of the key `times`; it must lie after the first and
// before the last.
KeySpan key_span(const std::vector<float>& times, float time) {
    const std::size_t k =
        static_cast<std::size_t>(std::upper_bound(times.begin(), times.end(), time) - times.begin())
        - 1;
    const float t0 = times[k];
    const float t1 = times[k + 1];
    const float span = t1 - t0;

    return {k, span > 0.0f ? (time - t0) / span : 0.0f, span};
}

// Writes cubic channel `c`'s value at `between` into `out`: Hermite
// between the two values, with the out tangent of one and the in tangent of the next, a rotation
// renormalised.
void sample_cubic(const PropRig::Channel& c, KeySpan between, float* out) {
    const std::size_t k = between.key;
    const std::size_t width = c.path == PropRig::Path::Rotation ? 4 : 3;
    const std::size_t stride = 3 * width;
    const float t = between.t;
    const float span = between.span;
    // In, value and out tangent per key, as glTF stores a cubic spline.
    const float* p0 = c.values.data() + k * stride + width;
    const float* m0 = c.values.data() + k * stride + 2 * width;
    const float* p1 = c.values.data() + (k + 1) * stride + width;
    const float* m1 = c.values.data() + (k + 1) * stride;
    const float t2 = t * t;
    const float t3 = t2 * t;

    // Each part of the value.
    for (std::size_t i = 0; i < width; ++i) {
        out[i] = (2 * t3 - 3 * t2 + 1) * p0[i] + (t3 - 2 * t2 + t) * span * m0[i]
                 + (-2 * t3 + 3 * t2) * p1[i] + (t3 - t2) * span * m1[i];
    }

    // A rotation is renormalised, since the spline does not keep its length.
    if (width == 4) {
        const Quat q = normalized({out[0], out[1], out[2], out[3]});

        std::copy(q.begin(), q.end(), out);
    }
}

// A channel's value at `time` into `out` (its width: 3 or 4).
void sample(const PropRig::Channel& c, float time, float* out) {
    const std::size_t width = c.path == PropRig::Path::Rotation ? 4 : 3;
    const std::size_t keys = c.times.size();
    const std::size_t stride = c.interpolation == PropRig::Interpolation::Cubic ? 3 * width : width;

    const std::size_t at =
        c.interpolation == PropRig::Interpolation::Cubic ? width : 0;  // the value
    const auto value = [&](std::size_t k) {
        return c.values.data() + k * stride + at;
    };

    // No keys, or fewer values than the keys need: leave `out` as it was.
    if (keys == 0 || c.values.size() < keys * stride) {
        return;
    }

    // One key, or a time before the first: hold the first key's value.
    if (keys == 1 || time <= c.times.front()) {
        std::copy(value(0), value(0) + width, out);
        return;
    }

    // A time past the last key: hold the last key's value.
    if (time >= c.times.back()) {
        std::copy(value(keys - 1), value(keys - 1) + width, out);
        return;
    }

    const auto [k, t, span] = key_span(c.times, time);

    // Step keys hold their value until the next key.
    if (c.interpolation == PropRig::Interpolation::Step) {
        std::copy(value(k), value(k) + width, out);
        return;
    }

    // Cubic keys: in, value and out tangent per key, as glTF stores a cubic spline.
    if (c.interpolation == PropRig::Interpolation::Cubic) {
        sample_cubic(c, {k, t, span}, out);
        return;
    }

    // Linear rotations are slerped.
    if (width == 4) {
        const Quat q = slerp(
            {value(k)[0], value(k)[1], value(k)[2], value(k)[3]},
            {value(k + 1)[0], value(k + 1)[1], value(k + 1)[2], value(k + 1)[3]},
            t
        );
        std::copy(q.begin(), q.end(), out);
        return;
    }

    // Linear translation or scale: blend each part.
    for (std::size_t i = 0; i < width; ++i) {
        out[i] = value(k)[i] + (value(k + 1)[i] - value(k)[i]) * t;
    }
}

}  // namespace

namespace {

// Returns the glTF file `name` parsed with its buffers loaded and validated, or null with
// `error` set when it cannot be read or is not valid. The caller frees it with cgltf_free.
cgltf_data* open_gltf(const std::string& name, std::string& error) {
    const cgltf_options options{};
    cgltf_data* data = nullptr;

    // The file must parse as glTF.
    if (cgltf_parse_file(&options, name.c_str(), &data) != cgltf_result_success) {
        error = std::format("cannot read glTF {}", name);
        return nullptr;
    }

    // The buffers it refers to must load too.
    if (cgltf_load_buffers(&options, data, name.c_str()) != cgltf_result_success) {
        cgltf_free(data);
        error = std::format("cannot read the buffers of {}", name);
        return nullptr;
    }

    // Accessors past their buffers, joints with no matrix: read nothing of a broken file.
    if (cgltf_validate(data) != cgltf_result_success) {
        cgltf_free(data);
        error = std::format("{} is not valid glTF", name);
        return nullptr;
    }

    return data;
}

// Copies each node of `data` into `rig`: its parent and the parts of its local transform the
// file gives.
void read_nodes(const cgltf_data* data, PropRig& rig) {
    rig.nodes.resize(data->nodes_count);

    // Copy each node's parent and the parts of its local transform the file gives.
    for (cgltf_size n = 0; n < data->nodes_count; ++n) {
        const cgltf_node& node = data->nodes[n];
        PropRig::Node& out = rig.nodes[n];

        out.parent = node_index(data, node.parent);

        // Nodes without a translation keep the zero default.
        if (node.has_translation) {
            std::copy(node.translation, node.translation + 3, out.translation.begin());
        }

        // Nodes without a rotation keep the identity default.
        if (node.has_rotation) {
            std::copy(node.rotation, node.rotation + 4, out.rotation.begin());
        }

        // Nodes without a scale keep the unit default.
        if (node.has_scale) {
            std::copy(node.scale, node.scale + 3, out.scale.begin());
        }
    }
}

// Adds each joint of `skin` that names a node of `data` to `rig`, with its number and inverse
// bind.
void read_skin(const cgltf_data* data, const cgltf_skin& skin, PropRig& rig) {
    // Each joint of the skin, with its number and inverse bind.
    for (cgltf_size j = 0; j < skin.joints_count; ++j) {
        PropRig::Joint joint;

        joint.node = node_index(data, skin.joints[j]);
        joint.number = joint_number(skin.joints[j], static_cast<int>(j));
        joint.inverse_bind = renderer::identity();

        // A skin with no inverse binds, or too few, keeps the identity for this joint.
        if (skin.inverse_bind_matrices != nullptr && j < skin.inverse_bind_matrices->count) {
            cgltf_accessor_read_float(skin.inverse_bind_matrices, j, joint.inverse_bind.data(), 16);
        }

        // A joint that names no node cannot be posed, so it is left out.
        if (joint.node >= 0) {
            rig.joints.push_back(joint);
            rig.palette_size = std::max(rig.palette_size, joint.number + 1);
        }
    }
}

// Returns the part of a node a channel of `path` drives; none for morph weights (the game has
// none) and anything else.
std::optional<PropRig::Path> channel_path(cgltf_animation_path_type path) {
    // Which part of the node the channel drives.
    switch (path) {
        case cgltf_animation_path_type_translation:
            return PropRig::Path::Translation;
        case cgltf_animation_path_type_rotation:
            return PropRig::Path::Rotation;
        case cgltf_animation_path_type_scale:
            return PropRig::Path::Scale;
        case cgltf_animation_path_type_invalid:
        case cgltf_animation_path_type_weights:
        case cgltf_animation_path_type_max_enum:
            return std::nullopt;  // morph weights: the game has none
    }

    return std::nullopt;
}

// Returns how a sampler of `type` blends its keys; anything glTF names but step and cubic is
// linear.
PropRig::Interpolation interpolation_of(cgltf_interpolation_type type) {
    // How the keys are blended.
    switch (type) {
        case cgltf_interpolation_type_step:
            return PropRig::Interpolation::Step;
        case cgltf_interpolation_type_cubic_spline:
            return PropRig::Interpolation::Cubic;
        case cgltf_interpolation_type_linear:
        case cgltf_interpolation_type_max_enum:
            return PropRig::Interpolation::Linear;
    }

    return PropRig::Interpolation::Linear;
}

// Returns `channel` of `data` with its key times and values; none when it drives no node's
// translation, rotation or scale, or its sampler lacks its times or values.
std::optional<PropRig::Channel> read_channel(
    const cgltf_data* data, const cgltf_animation_channel& channel
) {
    // A channel with no target node or no sampler drives nothing.
    if (channel.target_node == nullptr || channel.sampler == nullptr) {
        return std::nullopt;
    }

    PropRig::Channel out;
    const auto path = channel_path(channel.target_path);

    out.node = node_index(data, channel.target_node);

    // A channel that drives no translation, rotation or scale is not read.
    if (!path) {
        return std::nullopt;
    }

    out.path = *path;
    out.interpolation = interpolation_of(channel.sampler->interpolation);
    const cgltf_accessor* input = channel.sampler->input;
    const cgltf_accessor* output = channel.sampler->output;

    // A sampler missing its times or its values cannot be sampled.
    if (input == nullptr || output == nullptr) {
        return std::nullopt;
    }

    out.times.resize(input->count);

    // The key times, in seconds.
    for (cgltf_size k = 0; k < input->count; ++k) {
        cgltf_accessor_read_float(input, k, &out.times[k], 1);
    }

    const cgltf_size width = out.path == PropRig::Path::Rotation ? 4 : 3;

    out.values.resize(output->count * width);

    // The key values, `width` floats each.
    for (cgltf_size k = 0; k < output->count; ++k) {
        cgltf_accessor_read_float(output, k, &out.values[k * width], width);
    }

    return out;
}

// Returns animation `a` of `data`, named by the file or by its index, with each channel that
// drives one node's translation, rotation or scale.
PropRig::Animation read_animation(const cgltf_data* data, cgltf_size a) {
    const cgltf_animation& source = data->animations[a];
    PropRig::Animation animation;

    animation.name = source.name != nullptr ? source.name : std::format("animation_{}", a);

    // Each channel that drives one node's translation, rotation or scale.
    for (cgltf_size c = 0; c < source.channels_count; ++c) {
        auto out = read_channel(data, source.channels[c]);

        // A channel that drives nothing is left out.
        if (!out) {
            continue;
        }

        // The animation lasts until its latest key.
        if (!out->times.empty()) {
            animation.duration = std::max(animation.duration, out->times.back());
        }

        animation.channels.push_back(std::move(*out));
    }

    return animation;
}

}  // namespace

std::optional<PropRig> load_prop_rig(const std::filesystem::path& path, std::string& error) {
    const std::string name = path.string();
    cgltf_data* data = open_gltf(name, error);

    // A file that cannot be read has no rig.
    if (data == nullptr) {
        return std::nullopt;
    }

    PropRig rig;

    read_nodes(data, rig);

    // The skins of the meshes load_model reads, joints numbered as it numbers them.
    for (cgltf_size n = 0; n < data->nodes_count; ++n) {
        const cgltf_skin* skin = data->nodes[n].skin;

        // Only nodes with both a mesh and a skin are skinned meshes load_model reads.
        if (data->nodes[n].mesh != nullptr && skin != nullptr) {
            read_skin(data, *skin, rig);
        }
    }

    // No joints: there is nothing to animate, so there is no rig.
    if (rig.joints.empty()) {
        cgltf_free(data);
        return std::nullopt;
    }

    // Each animation, named by the file or by its index.
    for (cgltf_size a = 0; a < data->animations_count; ++a) {
        rig.animations.push_back(read_animation(data, a));
    }

    cgltf_free(data);

    return rig;
}

namespace {

// Returns `rig`'s nodes with each one `animation` drives posed at `time` over its rest transform.
std::vector<PropRig::Node> posed_nodes(
    const PropRig& rig, const PropRig::Animation& animation, float time
) {
    std::vector<PropRig::Node> nodes = rig.nodes;

    // Pose each node the animation drives at `time`, over its rest transform.
    for (const PropRig::Channel& c : animation.channels) {
        // A channel aimed at a node the rig does not have is skipped.
        if (c.node < 0 || static_cast<std::size_t>(c.node) >= nodes.size()) {
            continue;
        }

        PropRig::Node& n = nodes[static_cast<std::size_t>(c.node)];

        // The part of the node this channel writes.
        switch (c.path) {
            case PropRig::Path::Translation:
                sample(c, time, n.translation.data());
                break;
            case PropRig::Path::Rotation:
                sample(c, time, n.rotation.data());
                break;
            case PropRig::Path::Scale:
                sample(c, time, n.scale.data());
                break;
        }
    }

    return nodes;
}

// Returns each of `nodes`' matrices in the scene, from its parents' (in any order the file has
// them); a node in a loop of parents is composed only up to where the loop is found.
std::vector<Mat4> global_matrices(const std::vector<PropRig::Node>& nodes) {
    std::vector<Mat4> global(nodes.size());
    std::vector<char> done(nodes.size(), 0);

    // Each node's global matrix, made once its parents' are made.
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        std::vector<std::size_t> chain;

        // Walk up to the first parent already done (or the root), collecting the chain.
        for (int k = static_cast<int>(i); k >= 0 && !done[static_cast<std::size_t>(k)];
             k = nodes[static_cast<std::size_t>(k)].parent) {
            chain.push_back(static_cast<std::size_t>(k));

            // More steps than nodes means the parents form a loop.
            if (chain.size() > nodes.size()) {
                break;  // a loop: not a tree
            }
        }

        // Compose the chain from the top down, each node on its parent's global matrix.
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            const int parent = nodes[*it].parent;
            const Mat4 local = compose(nodes[*it]);

            global[*it] = parent >= 0 && done[static_cast<std::size_t>(parent)]
                              ? renderer::multiply(global[static_cast<std::size_t>(parent)], local)
                              : local;
            done[*it] = 1;
        }
    }

    return global;
}

}  // namespace

std::vector<std::array<float, 16>> prop_rig_palette(
    const PropRig& rig, int animation, float seconds, bool loop
) {
    // An animation the rig does not have, or a time that is not a number, gives no palette.
    if (animation < 0 || static_cast<std::size_t>(animation) >= rig.animations.size()
        || !std::isfinite(seconds)) {
        return {};
    }

    const PropRig::Animation& a = rig.animations[static_cast<std::size_t>(animation)];
    float time = seconds;

    // A zero-length animation keeps the time as given.
    if (a.duration > 0.0f) {
        time = loop ? std::fmod(seconds, a.duration) : std::clamp(seconds, 0.0f, a.duration);

        // fmod keeps the sign of a negative time; move it into the animation's length.
        if (time < 0.0f) {
            time += a.duration;
        }
    }

    const auto global = global_matrices(posed_nodes(rig, a, time));

    std::vector<std::array<float, 16>> palette(
        static_cast<std::size_t>(rig.palette_size), renderer::identity()
    );

    // Each joint's palette entry is its node's global matrix times its inverse bind.
    for (const PropRig::Joint& j : rig.joints) {
        palette[static_cast<std::size_t>(j.number)] =
            renderer::multiply(global[static_cast<std::size_t>(j.node)], j.inverse_bind);
    }

    return palette;
}

}  // namespace openrac::scene
