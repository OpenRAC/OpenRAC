// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The debug overlay's object picker: a ray from the camera through a point on the screen, cast on
// the CPU against the level's meshes posed as they are drawn this frame, and the hit it finds,
// written out as a JSON report. It is a developer tool: the game never asks it anything.

#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "polaris/core/renderer.h"
#include "polaris/features/scene/level.h"

namespace openrac::scene {
// The triangle a pick ray hit nearest the camera, and the object it belongs to.
struct PickHit {
    Layer layer = Layer::Terrain;                                   // The layer the object is in.
    unsigned instance = 0, model = 0, primitive = 0, triangle = 0;  // Where the face is found.
    int material = -1, class_id = -1;    // Material index and moby class id; -1 when none.
    std::uint64_t identity = 0;          // The live moby's temporal id; 0 when it has none.
    float distance = 0;                  // From the camera to the hit point, in world units.
    Vec3 position{}, object_position{};  // The hit point and the object's origin, in the world.
    std::array<float, 3> barycentric{};  // The hit point's weights on the face's three corners.
    std::array<Vec3, 3> face{};          // The face's corners in the world.
    std::array<Vec3, 8> bounds{};        // The object's posed box corners in the world.
    std::string name, texture;           // The model's name and its material's image path.
};

// The picker's last answer and when it was taken.
struct PickResult {
    bool sampled = false;        // True once a pick has been taken.
    int level = -1;              // The level number it was taken in; -1 before any.
    std::uint64_t tick = 0;      // The frame tick it was taken on.
    std::optional<PickHit> hit;  // Empty when the ray hit nothing.
};

// Returns `result` as one line of JSON (schema 1) ending in a newline. `game` and `class_name` are
// written as strings; the hit is null when `enabled` is false or nothing was hit.
std::string picker_report_json(
    const PickResult& result, bool enabled, std::string_view game, std::string_view class_name = {}
);

// Debug-only CPU mesh ray cast. Static model BVHs are built once on first use.
// Queries use the exact interpolated instance transforms and skinning palette.
class ObjectPicker {
public:
    // Drops the built meshes, so the next cast builds them again for the level it is given.
    void clear();
    // Casts a ray from `camera` through `ndc` (-1..1 on each axis) and returns the nearest hit
    // closer than 2000 units, or nothing. `live` is the frame's live mobys and `palette` their
    // joints. `layers` is a bit per Layer to search (the default: terrain, ties, shrubs, mobys);
    // the sky is never searched. Faces the material pass would hide are skipped, under
    // `materials` or else the level's own bindings, `enhanced` picking which look is drawn.
    std::optional<PickHit> cast(
        const LevelData& level,
        std::span<const Instance> live,
        std::span<const Mat4> palette,
        const renderer::Camera& camera,
        unsigned layers = 0x1e,
        std::array<float, 2> ndc = {0, 0},
        bool enhanced = false,
        const MaterialBindings* materials = nullptr
    );
    // Re-poses `hit` on this frame's copy of its object: the hit point, face, box and distance
    // follow it. False, leaving `hit` as it was, when the object or the face is gone.
    bool refresh(
        const LevelData& level,
        std::span<const Instance> live,
        std::span<const Mat4> palette,
        const renderer::Camera& camera,
        PickHit& hit
    );

private:
    // An axis-aligned box.
    struct Bounds {
        Vec3 low{}, high{};  // The smallest and largest corner.
    };

    // A model's triangle: its corners in the level's vertices, and where it sits in the model.
    struct Triangle {
        std::array<unsigned, 3> vertices{};  // Indices into the level's vertices.
        unsigned primitive = 0, number = 0;  // Its primitive and its index within it.
    };

    // One box of a mesh's BVH: a leaf holds `count` triangles from `first`, an inner node none.
    struct Node {
        Bounds bounds;                                       // Holds every triangle under it.
        unsigned first = 0, count = 0, left = 0, right = 0;  // Leaf range, or children's nodes.
    };

    // One model's triangles in BVH order and the BVH over them, its root at node 0.
    struct Mesh {
        std::vector<Triangle> triangles;  // Reordered by build so each leaf's are together.
        std::vector<Node> nodes;          // Empty for a model with no triangles.
    };

    // What one cast looks for, and the nearest hit it has found so far.
    struct CastQuery {
        const LevelData& level;                       // The level searched.
        std::span<const Instance> live;               // The frame's live mobys.
        std::span<const Mat4> palette;                // Their joints.
        const renderer::Camera& camera;               // The camera the ray starts at.
        bool enhanced = false;                        // The look whose materials are drawn.
        const MaterialBindings* materials = nullptr;  // Else the level's own bindings.
        Vec3 ray{};                                   // From the camera, of unit length.
        float nearest = 2000;                         // The nearest hit's distance so far.
        std::optional<PickHit> result;                // The nearest hit so far.
    };

    // One object a cast tests, and the ray in its model space.
    struct ObjectCast {
        const Instance& instance;                  // The object.
        const Mesh& mesh;                          // Its model's mesh.
        unsigned layer = 0, index = 0;             // Its layer and its index there.
        Vec3 origin{}, local_ray{};                // The ray in model space.
        bool skinned = false;                      // True when it has joints.
        std::unordered_map<unsigned, Vec3> posed;  // A skinned object's vertices posed so far.
        Bounds bounds;                             // Its box: posed for a skinned object.
    };

    // One mesh per model of the level, built on the first cast; empty until then.
    std::vector<Mesh> m_meshes;
    // Builds a mesh and its BVH for each of the level's models, skipping out-of-range faces.
    void load(const LevelData& level);
    // Returns model vertex `vertex` of `instance` in model space, skinned by `palette` when the
    // instance has joints; the instance's own matrix is not applied.
    [[nodiscard]] Vec3 posed_vertex(
        const LevelData& level,
        const Instance& instance,
        std::span<const Mat4> palette,
        unsigned vertex
    ) const;
    // Returns the box around every corner of `mesh`'s triangles `begin` to `end`.
    [[nodiscard]] static Bounds triangle_bounds(
        const Mesh& mesh, const LevelData& level, unsigned begin, unsigned end
    );
    // Grows `bounds` to take corner `p`; the `first` corner starts it, and clears `first`.
    static void take_corner(Bounds& bounds, Vec3 p, bool& first);
    // Returns `hit`'s object's box in model space: from its posed faces when it is skinned, from
    // the hit primitive's faces for terrain, and else `mesh`'s BVH root's box.
    [[nodiscard]] Bounds posed_bounds(
        const LevelData& level,
        const Instance& instance,
        std::span<const Mat4> palette,
        const Mesh& mesh,
        const PickHit& hit
    ) const;
    // Tests the object at `index` of `layer` against `query`'s ray, keeping a nearer hit.
    void cast_object(
        CastQuery& query, unsigned layer, unsigned index, const Instance& instance
    ) const;
    // A first, cheap test: true when the ray meets a skinned object's world sphere's box, or a
    // rigid object's BVH root box.
    [[nodiscard]] static bool near_object(const CastQuery& query, const ObjectCast& object);
    // Returns `object`'s model vertex `at` posed, reusing a skinned one posed in this cast.
    Vec3 cast_vertex(const CastQuery& query, ObjectCast& object, unsigned at) const;
    // Makes a skinned `object`'s box from its posed vertices; true when the ray meets it.
    bool near_posed_box(const CastQuery& query, ObjectCast& object) const;
    // Walks a rigid `object`'s BVH from its root, depth first, testing each leaf the ray meets.
    void walk_bvh(CastQuery& query, ObjectCast& object) const;
    // Tests face `t` of `object` against the ray; makes it the hit when it is the nearest so far.
    // A face the material pass would not draw in the look picked is not hit.
    void test_face(CastQuery& query, ObjectCast& object, const Triangle& t) const;
    // Returns the hit on face `t` (corners `face`) of `object` at `distance` (along the ray, then
    // the weights of the second and third corners).
    [[nodiscard]] static PickHit face_hit(
        const CastQuery& query,
        const ObjectCast& object,
        const Triangle& t,
        const std::array<Vec3, 3>& face,
        std::array<float, 3> distance
    );
    // Builds the BVH over `mesh`'s triangles `begin` to `end`, splitting at the median on the
    // longest axis until a node holds 8 or fewer. Returns the index of the node made.
    unsigned build(Mesh& mesh, const LevelData& level, unsigned begin, unsigned end);
    // Adds to `mesh` the whole triangles of `primitive`, numbered `p` in its model; a triangle
    // past the level's indices or naming a vertex it does not have is left out.
    static void add_primitive(
        Mesh& mesh, const LevelData& level, const Primitive& primitive, unsigned p
    );
};
}  // namespace openrac::scene
