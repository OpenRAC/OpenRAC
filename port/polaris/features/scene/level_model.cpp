// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The models of a level: its glTF files read into vertices, primitives and joints, and a model posed
// in its animation for a preview.

#include <algorithm>
#include <array>
#include <cgltf.h>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <stb_image.h>
#include <stdexcept>
#include <vector>

#include "common/log.h"
#include "polaris/features/scene/gltf_file.h"
#include "polaris/features/scene/joint_name.h"
#include "polaris/features/scene/level.h"
#include "polaris/features/scene/level_load.h"
#include "polaris/features/scene/level_read_ahead.h"

namespace openrac::scene {

namespace fs = std::filesystem;

namespace {

// The importer maps exported joint_NNN names to the game's stable joint numbers (joint_name.h). The
// palette has 256 slots: a number past 255 is 255, so that joint shares slot 255. Clamped, not
// refused, because every model loads through here (levels, mobys, props); logged.
int skin_joint(const cgltf_node* node, int fallback) {
    const int number =
        node != nullptr && node->name != nullptr ? joint_number(node->name, fallback) : fallback;

    // The palette has 256 slots; a higher joint number would index past it.
    if (number > 255) {
        log::warn(
            "joint {} is past 255: it shares palette slot 255",
            node && node->name ? node->name : "(unnamed)"
        );
        return 255;
    }

    return number;
}

// Retain bind frames so P*S skinning palettes can recover the attachment frame P.
void retain_bones(Model& model, const cgltf_skin& skin) {
    // Each joint of the skin becomes the bone of its game joint number.
    for (cgltf_size j = 0; j < skin.joints_count; ++j) {
        const auto* joint = skin.joints[j];
        const int number = skin_joint(joint, int(j));

        model.bones.resize(std::max(model.bones.size(), std::size_t(number + 1)));
        auto& bone = model.bones[std::size_t(number)];

        bone.name = joint && joint->name ? joint->name : "joint_" + std::to_string(number);
        Mat4 inverse{};

        // A glTF without inverse binds defines identity, not a guessed vertex-space pivot.
        if (skin.inverse_bind_matrices) {
            // A bind matrix that cannot be read leaves the bone unnamed, so it is not used as an
            // attachment.
            if (!cgltf_accessor_read_float(skin.inverse_bind_matrices, j, inverse.data(), 16)) {
                bone.name.clear();
                continue;
            }

            const auto bind = renderer::inverse_affine(inverse);

            // A bind matrix with no inverse also leaves the bone unnamed.
            if (bind) {
                bone.bind = *bind;
            } else {
                bone.name.clear();
            }
        }

        // The parent is the skin joint that is this joint's node parent; a root keeps -1.
        for (cgltf_size p = 0; p < skin.joints_count; ++p) {
            // Found the parent among the skin's joints.
            if (joint && joint->parent == skin.joints[p]) {
                bone.parent = skin_joint(skin.joints[p], int(p));
                break;
            }
        }
    }
}

}  // namespace

cgltf_data* open_gltf(const std::string& name, std::string& error) {
    const cgltf_options options{};
    cgltf_data* data = nullptr;

    // A file that does not parse fails the load.
    if (cgltf_parse_file(&options, name.c_str(), &data) != cgltf_result_success) {
        error = std::format("cannot read glTF {}", name);
        return nullptr;
    }

    // Buffers that cannot be read fail the load.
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

namespace {

// What load_model's steps share while they read one glTF file.
struct GltfRead {
    // The parsed file.
    const cgltf_data& data;
    // The file's folder, which its textures are named from.
    const fs::path& base;
    // The file's path, for the errors.
    const std::string& name;
    // The level the vertices, indices and materials go into.
    LevelData& level;
    // Why the read failed.
    std::string& error;
    // The model being filled.
    Model& model;
};

// The accessors of one triangle primitive that a vertex is read from; null for those it lacks.
struct VertexSources {
    // Positions, normals, texture coordinates and colours.
    const cgltf_accessor* positions = nullptr;
    const cgltf_accessor* normals = nullptr;
    const cgltf_accessor* uvs = nullptr;
    const cgltf_accessor* colours = nullptr;
    // The tie light slots, the export's own attribute.
    const cgltf_accessor* light_slots = nullptr;
    // A skinned mesh's joints and weights.
    const cgltf_accessor* joints = nullptr;
    const cgltf_accessor* weights = nullptr;
};

// The game joint number of each of `node`'s skin joints, in skin order (the exporter names them
// joint_NNN); none for an unskinned node. A skinned node's bones go into `model`.
std::vector<std::uint8_t> node_skin_joints(Model& model, const cgltf_node& node) {
    std::vector<std::uint8_t> skin_joints;

    // A skinned mesh keeps its bones and maps its skin joints to the game's joint numbers.
    if (node.skin != nullptr) {
        retain_bones(model, *node.skin);

        // One game joint number per skin joint, in skin order.
        for (cgltf_size j = 0; j < node.skin->joints_count; ++j) {
            const cgltf_node* joint = node.skin->joints[j];

            skin_joints.push_back(static_cast<std::uint8_t>(skin_joint(joint, int(j))));
        }
    }

    return skin_joints;
}

// The accessors `prim` reads its vertices from; joints and weights only when `skinned`.
VertexSources vertex_sources(const cgltf_primitive& prim, bool skinned) {
    VertexSources sources;

    sources.positions = attribute(prim, cgltf_attribute_type_position);
    sources.normals = attribute(prim, cgltf_attribute_type_normal);
    sources.uvs = attribute(prim, cgltf_attribute_type_texcoord);
    sources.colours = attribute(prim, cgltf_attribute_type_color);

    // The tie light slots are the export's own attribute, found by name.
    for (cgltf_size a = 0; a < prim.attributes_count; ++a) {
        // The export calls it _LIGHT_SLOT.
        if (prim.attributes[a].name != nullptr
            && std::strcmp(prim.attributes[a].name, "_LIGHT_SLOT") == 0) {
            sources.light_slots = prim.attributes[a].data;
        }
    }

    sources.joints = skinned ? attribute(prim, cgltf_attribute_type_joints) : nullptr;
    sources.weights = skinned ? attribute(prim, cgltf_attribute_type_weights) : nullptr;

    return sources;
}

// Reads vertex `i`'s joints and weights into `v`, each skin joint as the game's joint number;
// weighted joints raise `model`'s joint count.
void read_vertex_skin(
    const VertexSources& sources,
    cgltf_size i,
    const std::vector<std::uint8_t>& skin_joints,
    Vertex& v,
    Model& model
) {
    cgltf_uint js[4] = {0, 0, 0, 0};

    cgltf_accessor_read_uint(sources.joints, i, js, 4);
    cgltf_accessor_read_float(sources.weights, i, v.weights, 4);

    // Map each of the four skin joints to the game's joint number.
    for (int k = 0; k < 4; ++k) {
        v.joints[k] = js[k] < skin_joints.size() ? skin_joints[js[k]] : 0;

        // A skin index past the skin's joints has no weight; a weighted one raises the joint
        // count.
        if (js[k] >= skin_joints.size()) {
            v.weights[k] = 0.0f;
        } else if (v.weights[k] > 0.0f) {
            model.joints = std::max(model.joints, v.joints[k] + 1);
        }
    }
}

// Reads vertex `i`'s position and normal into `v`, placed by `world`; the position grows `model`'s
// bounds.
void read_vertex_place(
    const VertexSources& sources, cgltf_size i, const Mat4& world, Vertex& v, Model& model
) {
    Vec3 position{};

    cgltf_accessor_read_float(sources.positions, i, position.data(), 3);
    position = renderer::transform_point(world, position);
    std::copy(position.begin(), position.end(), v.position);
    grow(model.min, model.max, position);
    Vec3 normal{0.0f, 0.0f, 1.0f};

    // A vertex without a normal faces +z; a normal is turned by the node's rotation only.
    if (sources.normals != nullptr) {
        cgltf_accessor_read_float(sources.normals, i, normal.data(), 3);
        Mat4 rotation = world;

        rotation[12] = rotation[13] = rotation[14] = 0.0f;
        normal = renderer::normalize(renderer::transform_point(rotation, normal));
    }

    std::copy(normal.begin(), normal.end(), v.normal);
}

// Vertex `i` of a primitive read from `sources`, placed in model space by `world`.
Vertex read_vertex(
    const VertexSources& sources,
    cgltf_size i,
    const Mat4& world,
    const std::vector<std::uint8_t>& skin_joints,
    Model& model
) {
    Vertex v{};

    read_vertex_place(sources, i, world, v, model);

    // Texture coordinates, when the primitive has them.
    if (sources.uvs != nullptr) {
        cgltf_accessor_read_float(sources.uvs, i, v.uv, 2);
    }

    v.colour[0] = v.colour[1] = v.colour[2] = v.colour[3] = 1.0f;

    // A vertex colour, RGB or RGBA; white when the primitive has none.
    if (sources.colours != nullptr) {
        cgltf_accessor_read_float(
            sources.colours, i, v.colour, sources.colours->type == cgltf_type_vec3 ? 3 : 4
        );
    }

    v.light_slot = -1.0f;

    // A tie vertex's light slot; -1 when the primitive has none.
    if (sources.light_slots != nullptr) {
        cgltf_accessor_read_float(sources.light_slots, i, &v.light_slot, 1);
    }

    // A skinned vertex takes its joints and weights.
    if (sources.joints != nullptr && sources.weights != nullptr) {
        read_vertex_skin(sources, i, skin_joints, v, model);
    }

    return v;
}

// Adds `prim`'s indices to `level`, moved past `base_vertex`; an unindexed primitive draws its
// `vertex_count` vertices in order.
void add_indices(
    LevelData& level,
    const cgltf_primitive& prim,
    cgltf_size vertex_count,
    std::uint32_t base_vertex
) {
    // Indexed primitives keep their indices, moved past the vertices already in the level.
    if (prim.indices != nullptr) {
        // One index per index of the primitive.
        for (cgltf_size i = 0; i < prim.indices->count; ++i) {
            level.indices.push_back(
                base_vertex + static_cast<std::uint32_t>(cgltf_accessor_read_index(prim.indices, i))
            );
        }
    } else {
        // An unindexed primitive draws its vertices in order.
        // One index per vertex.
        for (cgltf_size i = 0; i < vertex_count; ++i) {
            level.indices.push_back(base_vertex + static_cast<std::uint32_t>(i));
        }
    }
}

// Sets `out`'s terrain fragment and chunk from a node named Terrain_MMM, or Terrain_cN_MMM for a
// streamed chunk's (OpenRAC Editor's openrac/tools/godot.py chunk_terrain).
void read_terrain_name(const char* name, Primitive& out) {
    const char* at = name + 8;
    long chunk = 0;

    // A 'c' marks a chunk number before the fragment's.
    if (*at == 'c') {
        // NOLINTNEXTLINE(misc-const-correctness): strtol takes a char**
        char* after = nullptr;

        chunk = std::strtol(at + 1, &after, 10);
        at = after != at + 1 && *after == '_' ? after + 1 : name;
    }

    // NOLINTNEXTLINE(misc-const-correctness): strtol takes a char**
    char* end = nullptr;
    const long fragment = std::strtol(at, &end, 10);

    // Only a whole, sane fragment number, and a chunk under 16, are kept.
    if (at != name && end != at && *end == 0 && fragment >= 0 && fragment < 1'000'000 && chunk >= 0
        && chunk < 16) {
        out.terrain_fragment = static_cast<int>(fragment);
        out.terrain_chunk = static_cast<int>(chunk);
    }
}

// Sets `out`'s sky shell or terrain fragment from its node's name.
void read_node_name(const cgltf_node& node, Primitive& out) {
    // A sky node is named Sky_N, N its shell number.
    if (node.name != nullptr && std::strncmp(node.name, "Sky_", 4) == 0) {
        out.shell = std::atoi(node.name + 4);
    }

    // A terrain node names its fragment and, for a streamed level, its chunk.
    if (node.name != nullptr && std::strncmp(node.name, "Terrain_", 8) == 0) {
        read_terrain_name(node.name, out);
    }
}

// Returns the middle of the box around `level`'s vertices from `first` to the last.
Vec3 middle_of(const LevelData& level, std::size_t first) {
    Vec3 middle{};

    // Each axis on its own.
    for (std::size_t axis = 0; first < level.vertices.size() && axis < 3; ++axis) {
        float low = level.vertices[first].position[axis];
        float high = low;

        // Grow the range by every vertex.
        for (std::size_t i = first; i < level.vertices.size(); ++i) {
            low = std::min(low, level.vertices[i].position[axis]);
            high = std::max(high, level.vertices[i].position[axis]);
        }

        middle[axis] = (low + high) / 2.0f;
    }

    return middle;
}

// Adds triangle primitive `prim` of `node` to the model, its vertices placed by `world`. False,
// with the error set, when its material cannot be read.
bool add_primitive(
    GltfRead& read,
    const cgltf_node& node,
    const cgltf_primitive& prim,
    const Mat4& world,
    const std::vector<std::uint8_t>& skin_joints
) {
    const VertexSources sources = vertex_sources(prim, !skin_joints.empty());
    const auto base_vertex = static_cast<std::uint32_t>(read.level.vertices.size());

    // Copy each vertex into the level's array, placed in model space.
    for (cgltf_size i = 0; i < sources.positions->count; ++i) {
        read.level.vertices.push_back(read_vertex(sources, i, world, skin_joints, read.model));
    }

    Primitive out;

    out.first_index = static_cast<std::uint32_t>(read.level.indices.size());
    add_indices(read.level, prim, sources.positions->count, base_vertex);
    out.index_count = static_cast<std::uint32_t>(read.level.indices.size()) - out.first_index;

    // material_index throws on an emission texture the baker cannot sample; that fails the load.
    try {
        out.material = material_index(prim, read.data, read.base, read.level);
    } catch (const std::runtime_error& failure) {
        read.error = std::format("{}: {}", read.name, failure.what());
        return false;
    }

    read_node_name(node, out);

    // A terrain primitive's middle, by which its chunk is told from another of the same size.
    if (out.terrain_fragment >= 0) {
        out.terrain_middle = middle_of(read.level, base_vertex);
    }

    read.model.primitives.push_back(out);

    return true;
}

// Adds the triangle primitives of `node`'s mesh to the model. False, with the error set, when a
// material cannot be read.
bool add_node(GltfRead& read, const cgltf_node& node) {
    // A skinned mesh is stored in its bind pose: its vertices as stored, with their skin.
    Mat4 world = renderer::identity();

    // An unskinned mesh is placed by its node's world transform.
    if (node.skin == nullptr) {
        cgltf_node_transform_world(&node, world.data());
    }

    const std::vector<std::uint8_t> skin_joints = node_skin_joints(read.model, node);

    // Each triangle primitive with positions becomes one Primitive of the model.
    for (cgltf_size p = 0; p < node.mesh->primitives_count; ++p) {
        const cgltf_primitive& prim = node.mesh->primitives[p];

        // Only triangle lists with positions are drawn.
        if (prim.type != cgltf_primitive_type_triangles
            || attribute(prim, cgltf_attribute_type_position) == nullptr) {
            continue;
        }

        // A material that cannot be read fails the load.
        if (!add_primitive(read, node, prim, world, skin_joints)) {
            return false;
        }
    }

    return true;
}

}  // namespace

std::optional<std::uint32_t> load_model(
    const fs::path& path, LevelData& level, std::string& error
) {
    const std::string name = path.string();
    GltfPtr data;

    // Another thread may have parsed it already.
    if (level.read_ahead) {
        data = level.read_ahead->take_gltf(path.lexically_normal().generic_string());
    }

    // Else it is parsed now.
    if (!data) {
        data.reset(open_gltf(name, error));
    }

    // A file that cannot be read fails the load.
    if (!data) {
        return std::nullopt;
    }

    const fs::path base = path.parent_path();
    Model model;

    model.name = path.filename().string();
    constexpr float kHuge = 3.0e38f;

    model.min = {kHuge, kHuge, kHuge};
    model.max = {-kHuge, -kHuge, -kHuge};
    GltfRead read{*data, base, name, level, error, model};

    // Every node with a mesh adds its primitives to the model; nodes without one (joints, empties)
    // add nothing.
    for (cgltf_size n = 0; n < data->nodes_count; ++n) {
        // A material that cannot be read fails the load.
        if (data->nodes[n].mesh != nullptr && !add_node(read, data->nodes[n])) {
            return std::nullopt;
        }
    }

    // A model with no primitives has no bounds.
    if (model.primitives.empty()) {
        model.min = model.max = Vec3{};
    }

    level.models.push_back(std::move(model));

    return static_cast<std::uint32_t>(level.models.size() - 1);
}

namespace {

// The keys of a sampler either side of a time, and how far the time is from the first to the
// second.
struct KeyPair {
    // The last key at or before the time, and the one after it (the last key at the end).
    cgltf_size a = 0;
    cgltf_size b = 0;
    // Their times.
    float ta = 0;
    float tb = 0;
    // 0 at the first key, 1 at the second; 0 for a step sampler.
    float weight = 0;
};

// The animation of `data` named `clip`; the last of that name wins. Null when there is none.
const cgltf_animation* find_clip(const cgltf_data& data, const char* clip) {
    const cgltf_animation* animation = nullptr;

    // Each animation of the file.
    for (cgltf_size i = 0; i < data.animations_count; ++i) {
        // This animation has the clip's name.
        if (data.animations[i].name && std::strcmp(data.animations[i].name, clip) == 0) {
            animation = &data.animations[i];
        }
    }

    return animation;
}

// How long `animation` lasts: as long as its longest sampler. Empty when a sampler has fewer keys
// than times, is a cubic spline, or its last time is not a real number.
std::optional<float> clip_duration(const cgltf_animation& animation) {
    float duration = 0;

    // Each sampler's last key.
    for (cgltf_size i = 0; i < animation.samplers_count; ++i) {
        const auto& sampler = animation.samplers[i];

        // Each sampler needs as many keys as times; cubic splines are not read.
        if (!sampler.input || !sampler.output || sampler.input->count == 0
            || sampler.output->count != sampler.input->count
            || sampler.interpolation == cgltf_interpolation_type_cubic_spline) {
            return std::nullopt;
        }

        float last = 0;

        // The last key's time has to be a real number.
        if (!cgltf_accessor_read_float(sampler.input, sampler.input->count - 1, &last, 1)
            || !std::isfinite(last)) {
            return std::nullopt;
        }

        duration = std::max(duration, last);
    }

    return duration;
}

// The keys of `sampler` either side of `time`.
KeyPair keys_around(const cgltf_animation_sampler& sampler, float time) {
    KeyPair keys;

    cgltf_accessor_read_float(sampler.input, 0, &keys.ta, 1);

    // Find the last key at or before `time`; the loop stops at the first later key or the end.
    while (keys.a + 1 < sampler.input->count) {
        cgltf_accessor_read_float(sampler.input, keys.a + 1, &keys.tb, 1);

        // The next key is past `time`, so `a` is the key before it.
        if (keys.tb > time) {
            break;
        }

        keys.ta = keys.tb;
        ++keys.a;
    }

    keys.b = std::min(keys.a + 1, sampler.input->count - 1);
    cgltf_accessor_read_float(sampler.input, keys.b, &keys.tb, 1);
    keys.weight = sampler.interpolation == cgltf_interpolation_type_step || keys.tb <= keys.ta
                      ? 0
                      : std::clamp((time - keys.ta) / (keys.tb - keys.ta), 0.0f, 1.0f);

    return keys;
}

// Blends the values of `sampler`'s `keys` into `value` (four numbers for a `rotation`, three
// otherwise), a second rotation flipped so it goes the short way round; `norm` is the squared
// length of the blend. False when a key's value cannot be read.
bool blend_keys(
    const cgltf_animation_sampler& sampler,
    const KeyPair& keys,
    bool rotation,
    std::array<float, 4>& value,
    float& norm
) {
    const int count = rotation ? 4 : 3;
    float from[4]{};
    float to[4]{};

    // Read the values of the keys on either side of the time.
    if (!cgltf_accessor_read_float(sampler.output, keys.a, from, count)
        || !cgltf_accessor_read_float(sampler.output, keys.b, to, count)) {
        return false;
    }

    const float weight = keys.weight;
    float dot = 0;

    // The dot product of the two keys, to tell which way round a rotation goes.
    for (int j = 0; j < count; ++j) {
        dot += from[j] * to[j];
    }

    // Blend the two keys, flipping the second rotation so it goes the short way round.
    for (int j = 0; j < count; ++j) {
        value[j] = from[j] * (1 - weight) + to[j] * weight * (rotation && dot < 0 ? -1 : 1);
        norm += value[j] * value[j];
    }

    return true;
}

// Sets the property of `node` that `path` names to `value`, a rotation normalised by its squared
// length `norm`. False for two opposite rotations blended to nothing, or a weight channel.
bool set_channel_value(
    cgltf_node& node, cgltf_animation_path_type path, const std::array<float, 4>& value, float norm
) {
    // A rotation is normalised; a translation or a scale is used as it is.
    if (path == cgltf_animation_path_type_rotation) {
        // Two opposite keys blended to nothing have no rotation.
        if (norm <= 0) {
            return false;
        }

        // Store the unit quaternion.
        for (int j = 0; j < 4; ++j) {
            node.rotation[j] = value[j] / std::sqrt(norm);
        }

        node.has_rotation = true;
    } else if (path == cgltf_animation_path_type_translation) {
        // A translation channel.
        std::copy_n(value.data(), 3, node.translation);
        node.has_translation = true;
    } else if (path == cgltf_animation_path_type_scale) {
        // A scale channel.
        std::copy_n(value.data(), 3, node.scale);
        node.has_scale = true;
    } else {
        // Weight channels are not read.
        return false;
    }

    return true;
}

// Sets the node property `channel` animates to its value at `time`. False when the channel is
// malformed or not one that is read.
bool sample_channel(const cgltf_animation_channel& channel, float time) {
    auto* node = channel.target_node;

    // A channel without a node or a sampler is malformed.
    if (!node || !channel.sampler) {
        return false;
    }

    const KeyPair keys = keys_around(*channel.sampler, time);
    const bool rotation = channel.target_path == cgltf_animation_path_type_rotation;
    std::array<float, 4> value{};
    float norm = 0;

    // Keys whose values cannot be read fail the clip.
    if (!blend_keys(*channel.sampler, keys, rotation, value, norm)) {
        return false;
    }

    node->has_matrix = false;

    return set_channel_value(*node, channel.target_path, value, norm);
}

// The skinning matrix of each of `skin`'s joints as the nodes are posed now (its world matrix times
// its inverse bind), by game joint number, for `bones` bones. Empty when a joint is missing or
// past the bones, or an inverse bind cannot be read.
std::optional<std::vector<Mat4>> skin_pose(const cgltf_skin& skin, std::size_t bones) {
    std::vector<Mat4> pose(bones, renderer::identity());

    // Each skin joint's skinning matrix is its world matrix times its inverse bind.
    for (cgltf_size j = 0; j < skin.joints_count; ++j) {
        const auto number = std::size_t(skin_joint(skin.joints[j], int(j)));

        // A missing joint or one past the bones fails the clip.
        if (!skin.joints[j] || number >= pose.size()) {
            return std::nullopt;
        }

        Mat4 world{};
        Mat4 inverse = renderer::identity();

        cgltf_node_transform_world(skin.joints[j], world.data());

        // An inverse bind that cannot be read fails the clip; without one it is identity.
        if (skin.inverse_bind_matrices
            && !cgltf_accessor_read_float(skin.inverse_bind_matrices, j, inverse.data(), 16)) {
            return std::nullopt;
        }

        pose[number] = renderer::multiply(world, inverse);
    }

    return pose;
}

// Samples `animation`, `duration` seconds long, at each 60 Hz frame onto `poses`: `skin`'s
// skinning matrices for `bones` bones. False when a channel or a joint cannot be read.
bool sample_poses(
    const cgltf_animation& animation,
    const cgltf_skin& skin,
    std::size_t bones,
    float duration,
    std::vector<std::vector<Mat4>>& poses
) {
    const int frames = std::max(1, int(std::ceil(duration * 60)));

    // Sample the clip at each 60 Hz frame.
    for (int frame = 0; frame < frames; ++frame) {
        const float time = float(frame) / 60;

        // Each channel sets one property of one node at this frame's time.
        for (cgltf_size i = 0; i < animation.channels_count; ++i) {
            // A channel that cannot be sampled fails the clip.
            if (!sample_channel(animation.channels[i], time)) {
                return false;
            }
        }

        auto pose = skin_pose(skin, bones);

        // A pose that cannot be made fails the clip.
        if (!pose) {
            return false;
        }

        poses.push_back(std::move(*pose));
    }

    return true;
}

// The vertices of `geometry` that `model`'s primitives use, sorted, each once.
std::vector<std::uint32_t> used_vertices(const Model& model, const LevelData& geometry) {
    std::vector<std::uint32_t> vertices;

    // Gather the vertices the model's primitives use.
    for (const auto& primitive : model.primitives) {
        // Each index of the primitive.
        for (std::uint32_t i = 0; i < primitive.index_count; ++i) {
            vertices.push_back(geometry.indices[primitive.first_index + i]);
        }
    }

    std::sort(vertices.begin(), vertices.end());
    vertices.erase(std::unique(vertices.begin(), vertices.end()), vertices.end());

    return vertices;
}

// `vertex` skinned by its four joints in `pose`; as it is when no joint of the pose weighs on it.
Vec3 posed_vertex(const Vertex& vertex, const std::vector<Mat4>& pose) {
    const Vec3 position{vertex.position[0], vertex.position[1], vertex.position[2]};
    Vec3 skinned{};
    float weight = 0;

    // Skin the vertex by its four joints.
    for (int j = 0; j < 4; ++j) {
        // A joint with no weight or not in the pose does not move the vertex.
        if (vertex.weights[j] <= 0 || vertex.joints[j] >= pose.size()) {
            continue;
        }

        const auto point = renderer::transform_point(pose[vertex.joints[j]], position);

        // Add the joint's weighted point.
        for (int axis = 0; axis < 3; ++axis) {
            skinned[axis] += point[axis] * vertex.weights[j];
        }

        weight += vertex.weights[j];
    }

    return weight > 0 ? skinned : position;
}

// Sets `model`'s preview bounds to those of its vertices in `geometry` posed in every one of
// `poses`; a model with no vertices keeps its bind-pose bounds.
void take_preview_bounds(
    Model& model, const std::vector<std::vector<Mat4>>& poses, const LevelData& geometry
) {
    const std::vector<std::uint32_t> vertices = used_vertices(model, geometry);
    Vec3 low{3.0e38f, 3.0e38f, 3.0e38f};
    Vec3 high{-3.0e38f, -3.0e38f, -3.0e38f};

    // Pose every used vertex in every frame and grow the bounds.
    for (const auto& pose : poses) {
        // Each vertex the model uses.
        for (const auto index : vertices) {
            grow(low, high, posed_vertex(geometry.vertices[index], pose));
        }
    }

    // A model with no vertices keeps its bind-pose bounds.
    if (!vertices.empty()) {
        model.preview_min = low;
        model.preview_max = high;
        model.preview_bounds = true;
    }
}

}  // namespace

bool load_preview_animation(
    const fs::path& path, Model& model, const char* clip, const LevelData* geometry
) {
    const cgltf_options options{};
    cgltf_data* raw = nullptr;
    const auto name = path.string();

    // A file that does not parse has no animation.
    if (cgltf_parse_file(&options, name.c_str(), &raw) != cgltf_result_success) {
        return false;
    }

    const std::unique_ptr<cgltf_data, decltype(&cgltf_free)> data(raw, cgltf_free);

    // The poses need the buffers, one skin and the model's bones.
    if (cgltf_load_buffers(&options, raw, name.c_str()) != cgltf_result_success
        || raw->skins_count != 1 || model.bones.empty()) {
        return false;
    }

    const cgltf_animation* animation = find_clip(*raw, clip);

    // A file without the clip leaves the model's pose as it was.
    const std::optional<float> duration =
        animation ? clip_duration(*animation) : std::optional<float>{};

    // No clip, a sampler that is not read, or a clip past 30 seconds: retail weapon display
    // sequences can be a single authored pose at time zero.
    if (!duration || *duration < 0 || *duration > 30) {
        return false;
    }

    std::vector<std::vector<Mat4>> poses;

    // A channel or a joint that cannot be read fails the clip.
    if (!sample_poses(*animation, raw->skins[0], model.bones.size(), *duration, poses)) {
        return false;
    }

    // With the level's geometry, take the bounds of the posed vertices.
    if (geometry) {
        take_preview_bounds(model, poses, *geometry);
    }

    model.preview_poses = std::move(poses);

    return true;
}

std::uint32_t add_box_model(LevelData& level) {
    Model model;

    model.name = "box";
    model.min = {-0.25f, -0.25f, 0.0f};
    model.max = {0.25f, 0.25f, 0.5f};
    const Material plain;

    level.materials.push_back(plain);
    const int material = static_cast<int>(level.materials.size() - 1);

    // Six faces, each its own four corners so every face has its normal.
    const float faces[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    Primitive prim;

    prim.first_index = static_cast<std::uint32_t>(level.indices.size());
    prim.material = material;

    // Each face of the box, by its outward normal.
    for (const auto& n : faces) {
        // Two axes across the face.
        const Vec3 normal{n[0], n[1], n[2]};
        const Vec3 a = std::abs(n[2]) > 0.5f ? Vec3{1, 0, 0} : Vec3{0, 0, 1};
        const Vec3 b = renderer::cross(normal, a);
        const auto first = static_cast<std::uint32_t>(level.vertices.size());

        // The face's four corners, at -1 or +1 along each of its two axes.
        for (int corner = 0; corner < 4; ++corner) {
            const float u = (corner & 1) != 0 ? 1.0f : -1.0f;
            const float w = (corner & 2) != 0 ? 1.0f : -1.0f;
            Vertex v{};

            v.light_slot = -1.0f;

            // Place the corner on a 0.5 cube centred at the origin.
            for (int i = 0; i < 3; ++i) {
                v.position[i] = 0.25f * (normal[i] + u * a[i] + w * b[i]);
                v.normal[i] = normal[i];
            }

            v.position[2] += 0.25f;
            v.uv[0] = (u + 1.0f) / 2.0f;
            v.uv[1] = (w + 1.0f) / 2.0f;
            v.colour[0] = v.colour[1] = v.colour[2] = v.colour[3] = 1.0f;
            level.vertices.push_back(v);
        }

        // Two triangles per face.
        for (const std::uint32_t i : {0u, 1u, 2u, 1u, 3u, 2u}) {
            level.indices.push_back(first + i);
        }
    }

    prim.index_count = static_cast<std::uint32_t>(level.indices.size()) - prim.first_index;
    model.primitives.push_back(prim);
    level.models.push_back(std::move(model));

    return static_cast<std::uint32_t>(level.models.size() - 1);
}

std::vector<renderer::Rgba8Image> load_sky_textures(
    const fs::path& dir, const fs::path& overrides
) {
    std::vector<renderer::Rgba8Image> out;
    LevelData level;

    level.dir = dir;
    level.overrides = overrides;

    // Sky textures are numbered from 0 with no gap; 64 is the most read.
    for (int i = 0; i < 64; ++i) {
        const fs::path original = dir / "textures" / std::format("sky_{:04d}.png", i);

        // The first missing number ends the list.
        if (!fs::exists(original)) {
            break;
        }

        // The sprites' corners take the whole picture (0..1), so a replacement may be any size.
        const fs::path path = override_of(original, level, nullptr);
        int w = 0;
        int h = 0;
        int channels = 0;
        renderer::Rgba8Image image;

        // A picture that cannot be read stays an empty image.
        if (unsigned char* pixels = stbi_load(path.string().c_str(), &w, &h, &channels, 4)) {
            image = renderer::Rgba8Image(w, h);
            std::copy(
                pixels, pixels + static_cast<std::ptrdiff_t>(w) * h * 4, image.pixels.begin()
            );
            stbi_image_free(pixels);
        }

        out.push_back(std::move(image));
    }

    return out;
}

}  // namespace openrac::scene
