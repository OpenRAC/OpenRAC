// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A mod's prop mesh (.glb) with a skeleton and animations (openrac_api.prop_animate): its joints'
// tree, their inverse binds and the animations' channels, and the skinning palette at a time into
// one. load_model keeps the mesh in its bind pose with the joints numbered as here (joint_NNN, else
// the joint's index in its skin), so the palette's entry for a joint is its matrix.

#pragma once

#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace openrac::scene {

// A prop's skeleton and animations, read from its .glb. A plain value, copied freely.
struct PropRig {
    // A node of the file with its rest transform, in the file's node order.
    struct Node {
        int parent = -1;  // Index of the parent node; -1 for a root.
        std::array<float, 3> translation{0.0f, 0.0f, 0.0f};     // Rest translation.
        std::array<float, 4> rotation{0.0f, 0.0f, 0.0f, 1.0f};  // x, y, z, w
        std::array<float, 3> scale{1.0f, 1.0f, 1.0f};           // Rest scale per axis.
    };

    // A joint of a skin: the node that moves it and its palette slot.
    struct Joint {
        int node = 0;                          // Index of the joint's node.
        int number = 0;                        // its palette entry
        std::array<float, 16> inverse_bind{};  // column-major
    };
    // The part of a node a channel drives.
    enum class Path {
        Translation,
        Rotation,
        Scale
    };
    // How a channel blends between its keys, as glTF names them (CUBICSPLINE for Cubic).
    enum class Interpolation {
        Linear,
        Step,
        Cubic
    };

    // One animated part of one node: its key times and values.
    struct Channel {
        int node = 0;                                         // Index of the node it drives.
        Path path = Path::Translation;                        // The part it drives.
        Interpolation interpolation = Interpolation::Linear;  // How keys blend.
        std::vector<float> times;                             // Key times in seconds.
        std::vector<float> values;  // width a key (three of them for a cubic one)
    };

    // A named animation: its channels and its length.
    struct Animation {
        std::string name;               // The file's name, else animation_N.
        float duration = 0.0f;          // Seconds to its latest key.
        std::vector<Channel> channels;  // The channels it plays.
    };

    std::vector<Node> nodes;            // Every node of the file.
    std::vector<Joint> joints;          // The joints of the skinned meshes.
    int palette_size = 0;               // One past the highest joint number.
    std::vector<Animation> animations;  // The file's animations, in its order.
};

// The rig of the .glb at `path`; nothing when it cannot be read or has no skin. `error` says why
// when it cannot be read.
std::optional<PropRig> load_prop_rig(const std::filesystem::path& path, std::string& error);

// The skinning palette (column-major matrices, entry = joint number) of `animation` at `seconds`
// (looped over its length, else held at its ends); empty for an animation the rig does not have.
std::vector<std::array<float, 16>> prop_rig_palette(
    const PropRig& rig, int animation, float seconds, bool loop
);

}  // namespace openrac::scene
