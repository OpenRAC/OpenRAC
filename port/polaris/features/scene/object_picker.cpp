// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The object picker's ray cast (object_picker.h): the per-model BVHs, the ray and box and
// triangle tests, the posing of skinned vertices, and the JSON report's writer.

#include "polaris/features/scene/object_picker.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>
#include <unordered_map>

#include "polaris/features/scene/material_overrides.h"

namespace openrac::scene {
namespace {
// Returns `a - b`.
Vec3 minus(Vec3 a, Vec3 b) {
    // The three axes in turn.
    for (unsigned i = 0; i < 3; ++i) {
        a[i] -= b[i];
    }

    return a;
}

// Returns a level vertex's position.
Vec3 point(const Vertex& v) {
    return {v.position[0], v.position[1], v.position[2]};
}

// Affine inverse, including nonuniform scale. Singular objects cannot be picked.
bool inverse(const Mat4& m, Mat4& out) {
    const Vec3 a{m[0], m[1], m[2]};

    const float determinant =
        renderer::dot(a, renderer::cross({m[4], m[5], m[6]}, {m[8], m[9], m[10]}));
    const auto inverted = renderer::inverse_affine(m);

    // A flat or broken matrix has no inverse, and its object cannot be hit.
    if (!inverted || !std::isfinite(determinant) || std::abs(determinant) < 1e-12f) {
        return false;
    }

    out = *inverted;

    return true;
}

// Returns `d` turned by `m`'s 3x3 part, without its translation.
Vec3 direction(const Mat4& m, Vec3 d) {
    Vec3 out{};

    // Each output axis is one row of the 3x3 part dotted with `d`.
    for (unsigned i = 0; i < 3; ++i) {
        out[i] = m[i] * d[0] + m[4 + i] * d[1] + m[8 + i] * d[2];
    }

    return out;
}

// True when the ray from `origin` along `ray` meets the box from `lo` to `hi` between 0.05 and
// `limit` (in lengths of `ray`): the slab test.
bool box(Vec3 lo, Vec3 hi, Vec3 origin, Vec3 ray, float limit) {
    float near = .05f;
    float far = limit;

    // Narrow the ray's span inside the box one axis at a time.
    for (unsigned i = 0; i < 3; ++i) {
        // A ray flat on this axis meets the box only if it starts between the box's two faces.
        if (std::abs(ray[i]) < 1e-12f) {
            // It starts outside them, so it never enters.
            if (origin[i] < lo[i] || origin[i] > hi[i]) {
                return false;
            }

            continue;
        }

        float a = (lo[i] - origin[i]) / ray[i];
        float b = (hi[i] - origin[i]) / ray[i];

        // Order the two crossings so `a` is where the ray enters this slab.
        if (a > b) {
            std::swap(a, b);
        }

        near = std::max(near, a);
        far = std::min(far, b);

        // The spans no longer overlap: the ray passes beside the box.
        if (near > far) {
            return false;
        }
    }

    return true;
}

// The Moller-Trumbore ray and triangle test on the corners `face`. Returns the distance along
// `ray` and the hit's weights on the second and third corners, when the ray meets the triangle
// between 0.05 and `limit`.
std::optional<std::array<float, 3>> triangle(
    const std::array<Vec3, 3>& face, Vec3 origin, Vec3 ray, float limit
) {
    const Vec3& a = face[0];
    const auto e1 = minus(face[1], a);
    const auto e2 = minus(face[2], a);
    const auto p = renderer::cross(ray, e2);
    const float determinant = renderer::dot(e1, p);

    // A ray in the triangle's plane, or a flat triangle, never hits it.
    if (std::abs(determinant) < 1e-10f) {
        return {};
    }

    auto t = minus(origin, a);
    const float u = renderer::dot(t, p) / determinant;

    // The hit point's weight on `b` puts it outside the triangle.
    if (u < 0 || u > 1) {
        return {};
    }

    auto q = renderer::cross(t, e1);
    const float v = renderer::dot(ray, q) / determinant;

    // The weight on `c`, or the two together, put it outside the triangle.
    if (v < 0 || u + v > 1) {
        return {};
    }

    const float distance = renderer::dot(e2, q) / determinant;

    // A hit nearer than 0.05 or not before `limit` does not count.
    return std::isfinite(distance) && distance >= .05f && distance < limit
               ? std::optional(std::array<float, 3>{distance, u, v})
               : std::nullopt;
}

// Returns `hit`'s object in this frame, from `live` for a moby and from `level` otherwise; null
// when it is gone.
const Instance* find_instance(
    const LevelData& level, std::span<const Instance> live, const PickHit& hit
) {
    auto instances = hit.layer == Layer::Mobys
                         ? live
                         : std::span<const Instance>(level.instances[unsigned(hit.layer)]);
    const Instance* instance = nullptr;

    // A live moby is found again by its identity, since its index changes from frame to frame.
    if (hit.layer == Layer::Mobys && hit.identity) {
        // Search the live mobys.
        for (const auto& i : instances) {
            // Same identity and same model: the moby picked before.
            if (i.temporal_id == hit.identity && i.model == hit.model) {
                instance = &i;
                break;
            }
        }
    } else if (hit.instance < instances.size() && instances[hit.instance].model == hit.model) {
        // Other layers keep their order: the same index is the same object if its model matches.
        instance = &instances[hit.instance];
    }

    return instance;
}

// Returns the ray from `camera` through `ndc` (-1..1 on each axis), in the world and of unit
// length; none for a broken camera that gives no usable ray.
std::optional<Vec3> pick_ray(const renderer::Camera& camera, std::array<float, 2> ndc) {
    Vec3 view_ray{0, 0, -1};

    // The screen point's x in view space, undoing the projection's scale and offset.
    if (std::abs(camera.projection[0]) > 1e-8f) {
        view_ray[0] = (ndc[0] + camera.projection[8]) / camera.projection[0];
    }

    // The same for y.
    if (std::abs(camera.projection[5]) > 1e-8f) {
        view_ray[1] = (ndc[1] + camera.projection[9]) / camera.projection[5];
    }

    const auto& v = camera.view;

    const Vec3 ray = renderer::normalize(
        {v[0] * view_ray[0] + v[1] * view_ray[1] + v[2] * view_ray[2],
         v[4] * view_ray[0] + v[5] * view_ray[1] + v[6] * view_ray[2],
         v[8] * view_ray[0] + v[9] * view_ray[1] + v[10] * view_ray[2]}
    );

    // A broken camera gives no usable ray.
    if (!std::all_of(ray.begin(), ray.end(), [](float value) { return std::isfinite(value); })
        || renderer::dot(ray, ray) < .5f) {
        return std::nullopt;
    }

    return ray;
}

// Returns the 8 corners in the world of the box from `low` to `high` under `matrix`: bit k of
// a corner's index picks the high side on axis k.
std::array<Vec3, 8> world_box(const Mat4& matrix, Vec3 low, Vec3 high) {
    std::array<Vec3, 8> corners{};

    // The box's 8 corners: bit k of `c` picks the high side on axis k.
    for (unsigned c = 0; c < 8; ++c) {
        Vec3 p;

        // Each axis takes the low or high side by its bit.
        for (unsigned k = 0; k < 3; ++k) {
            p[k] = (c & (1u << k)) ? high[k] : low[k];
        }

        corners[c] = renderer::transform_point(matrix, p);
    }

    return corners;
}

// Names `hit` from `level`: its class when it is a `moby`, and its material's image path.
void name_hit(PickHit& hit, const LevelData& level, bool moby) {
    // A moby hit names its class: the class whose model it is.
    if (moby) {
        // Search the level's moby classes.
        for (const auto& [id, model] : level.moby_classes) {
            // The first class with this model is the one reported.
            if (model.first == level.material_model(hit.model)) {
                hit.class_id = id;
                break;
            }
        }
    }

    // A hit with a known material reports its image's path.
    if (hit.material >= 0 && unsigned(hit.material) < level.materials.size()) {
        const int image = level.materials[unsigned(hit.material)].image;

        // The material has an image the level knows.
        if (image >= 0 && unsigned(image) < level.image_paths.size()) {
            hit.texture = level.image_paths[unsigned(image)];
        }
    }
}

}  // namespace

void ObjectPicker::clear() {
    m_meshes.clear();
}

ObjectPicker::Bounds ObjectPicker::triangle_bounds(
    const Mesh& mesh, const LevelData& level, unsigned begin, unsigned end
) {
    const float infinity = std::numeric_limits<float>::infinity();
    Bounds bounds{{infinity, infinity, infinity}, {-infinity, -infinity, -infinity}};

    // Grow the box around every corner of the node's triangles.
    for (unsigned i = begin; i < end; ++i) {
        // The triangle's three corners.
        for (auto vertex : mesh.triangles[i].vertices) {
            // Widen the box on each axis to take the corner.
            for (unsigned c = 0; c < 3; ++c) {
                const float value = level.vertices[vertex].position[c];

                bounds.low[c] = std::min(bounds.low[c], value);
                bounds.high[c] = std::max(bounds.high[c], value);
            }
        }
    }

    return bounds;
}

unsigned ObjectPicker::build(Mesh& mesh, const LevelData& level, unsigned begin, unsigned end) {
    const Bounds bounds = triangle_bounds(mesh, level, begin, end);
    const unsigned at = unsigned(mesh.nodes.size());

    mesh.nodes.push_back({bounds, begin, end - begin});

    // A node of more than 8 triangles is split in two at the median and keeps none itself.
    if (end - begin > 8) {
        unsigned axis = 0;

        // Split along the axis the box is longest on.
        for (unsigned c = 1; c < 3; ++c) {
            // This axis is longer than the longest so far.
            if (bounds.high[c] - bounds.low[c] > bounds.high[axis] - bounds.low[axis]) {
                axis = c;
            }
        }

        auto centroid = [&](const Triangle& t) {
            float sum = 0;

            // The corners summed on the split axis: three times the centroid, enough to order by.
            for (auto v : t.vertices) {
                sum += level.vertices[v].position[axis];
            }

            return sum;
        };
        const unsigned middle = begin + (end - begin) / 2;

        std::nth_element(
            mesh.triangles.begin() + begin,
            mesh.triangles.begin() + middle,
            mesh.triangles.begin() + end,
            [&](const auto& a, const auto& b) { return centroid(a) < centroid(b); }
        );
        const unsigned left = build(mesh, level, begin, middle);
        const unsigned right = build(mesh, level, middle, end);

        mesh.nodes[at].left = left;
        mesh.nodes[at].right = right;
        mesh.nodes[at].count = 0;
    }

    return at;
}

void ObjectPicker::add_primitive(
    Mesh& mesh, const LevelData& level, const Primitive& primitive, unsigned p
) {
    // Each three indices make one triangle.
    for (unsigned i = 0; i + 2 < primitive.index_count; i += 3) {
        // A primitive running past the level's index buffer is cut short there.
        if (std::size_t(primitive.first_index) + i + 2 >= level.indices.size()) {
            break;
        }

        const Triangle t{
            {level.indices[primitive.first_index + i],
             level.indices[primitive.first_index + i + 1],
             level.indices[primitive.first_index + i + 2]},
            p,
            i / 3
        };

        // A triangle naming a vertex the level does not have is left out.
        if (std::all_of(t.vertices.begin(), t.vertices.end(), [&](auto v) {
                return v < level.vertices.size();
            })) {
            mesh.triangles.push_back(t);
        }
    }
}

void ObjectPicker::load(const LevelData& level) {
    m_meshes.resize(level.models.size());

    // One mesh per model, in the level's model order.
    for (unsigned m = 0; m < level.models.size(); ++m) {
        auto& mesh = m_meshes[m];

        // Every primitive's triangles go into the model's one mesh.
        for (unsigned p = 0; p < level.models[m].primitives.size(); ++p) {
            add_primitive(mesh, level, level.models[m].primitives[p], p);
        }

        // A model with no triangles gets no BVH, and casts skip it.
        if (!mesh.triangles.empty()) {
            build(mesh, level, 0, unsigned(mesh.triangles.size()));
        }
    }
}

Vec3 ObjectPicker::posed_vertex(
    const LevelData& level, const Instance& instance, std::span<const Mat4> palette, unsigned at
) const {
    const auto& source = level.vertices[at];
    Vec3 p = point(source);
    float total = 0;

    // The weights' total says whether the vertex is skinned at all.
    for (const float w : source.weights) {
        total += w;
    }

    // A skinned vertex is the weighted sum of its joints' transforms of it; others stay as is.
    if (instance.palette >= 0 && total > 0) {
        p = {};

        // Each of the vertex's four joint slots.
        for (unsigned j = 0; j < 4; ++j) {
            // An unused slot adds nothing.
            if (source.weights[j] == 0) {
                continue;
            }

            const std::size_t joint = std::size_t(instance.palette) + source.joints[j];

            // A joint past the frame's palette is left out.
            if (joint >= palette.size()) {
                continue;
            }

            Vec3 q = renderer::transform_point(palette[joint], point(source));

            // Add this joint's share of the position.
            for (unsigned c = 0; c < 3; ++c) {
                p[c] += source.weights[j] * q[c];
            }
        }
    }

    return p;
}

void ObjectPicker::take_corner(Bounds& bounds, Vec3 p, bool& first) {
    // The first corner starts the box; the rest widen it.
    if (first) {
        bounds = {p, p};
        first = false;
    } else {
        // Widen the box on each axis to take the corner.
        for (unsigned c = 0; c < 3; ++c) {
            bounds.low[c] = std::min(bounds.low[c], p[c]);
            bounds.high[c] = std::max(bounds.high[c], p[c]);
        }
    }
}

ObjectPicker::Bounds ObjectPicker::posed_bounds(
    const LevelData& level,
    const Instance& instance,
    std::span<const Mat4> palette,
    const Mesh& mesh,
    const PickHit& hit
) const {
    auto bounds = mesh.nodes[0].bounds;

    // A skinned object's box comes from its posed faces, terrain's from the hit primitive's faces
    // only; the rest use the BVH root's box.
    if (instance.palette >= 0 || hit.layer == Layer::Terrain) {
        bool first = true;

        // The faces that make up the box.
        for (const auto& t : mesh.triangles) {
            // Terrain's box covers only the hit primitive's faces.
            if (hit.layer == Layer::Terrain && t.primitive != hit.primitive) {
                continue;
            }

            // Each corner of the face, posed.
            for (auto at : t.vertices) {
                take_corner(bounds, posed_vertex(level, instance, palette, at), first);
            }
        }
    }

    return bounds;
}

bool ObjectPicker::refresh(
    const LevelData& level,
    std::span<const Instance> live,
    std::span<const Mat4> palette,
    const renderer::Camera& camera,
    PickHit& hit
) {
    // Nothing was built yet, or the hit names a model this level does not have.
    if (m_meshes.empty() || hit.model >= m_meshes.size()) {
        return false;
    }

    const Instance* instance = find_instance(level, live, hit);

    // The object is gone from this frame.
    if (!instance) {
        return false;
    }

    const auto& mesh = m_meshes[hit.model];

    auto selected = std::find_if(mesh.triangles.begin(), mesh.triangles.end(), [&](const auto& t) {
        return t.primitive == hit.primitive && t.number == hit.triangle;
    });

    // The mesh has no face with the hit's primitive and number.
    if (selected == mesh.triangles.end()) {
        return false;
    }

    const auto bounds = posed_bounds(level, *instance, palette, mesh, hit);

    hit.object_position = {instance->matrix[12], instance->matrix[13], instance->matrix[14]};
    hit.position = {};

    // Pose the face's corners into the world and put the hit at the same weights on them.
    for (unsigned c = 0; c < 3; ++c) {
        hit.face[c] = renderer::transform_point(
            instance->matrix, posed_vertex(level, *instance, palette, selected->vertices[c])
        );

        // The hit point is the corners weighted by its barycentric weights.
        for (unsigned k = 0; k < 3; ++k) {
            hit.position[k] += hit.face[c][k] * hit.barycentric[c];
        }
    }

    hit.bounds = world_box(instance->matrix, bounds.low, bounds.high);

    auto delta = minus(hit.position, camera.position);

    hit.distance = std::sqrt(renderer::dot(delta, delta));

    return true;
}

// NOLINTNEXTLINE(readability-function-size): public API with eight inputs, kept for its callers
std::optional<PickHit> ObjectPicker::cast(
    const LevelData& level,
    std::span<const Instance> live,
    std::span<const Mat4> palette,
    const renderer::Camera& camera,
    unsigned layers,
    std::array<float, 2> ndc,
    bool enhanced,
    const MaterialBindings* materials
) {
    // The meshes are built on the first cast after a clear.
    if (m_meshes.empty()) {
        load(level);
    }

    const auto ray = pick_ray(camera, ndc);

    // A broken camera gives no usable ray, so nothing is hit.
    if (!ray) {
        return {};
    }

    CastQuery query{
        .level = level,
        .live = live,
        .palette = palette,
        .camera = camera,
        .enhanced = enhanced,
        .materials = materials,
        .ray = *ray,
        .result = {},
    };

    // Search each layer the caller asked for; layer 0, the sky, is never searched.
    for (unsigned layer = 1; layer < kLayerCount; ++layer) {
        // The caller left this layer out.
        if (!(layers & (1u << layer))) {
            continue;
        }

        // Mobys come from this frame's live list, the other layers from the level.
        auto instances = layer == unsigned(Layer::Mobys)
                             ? live
                             : std::span<const Instance>(level.instances[layer]);

        // Test each object of the layer.
        for (unsigned index = 0; index < instances.size(); ++index) {
            cast_object(query, layer, index, instances[index]);
        }
    }

    // Fill the hit's box and distance the way refresh does each frame.
    if (query.result) {
        refresh(level, live, palette, camera, *query.result);
    }

    return std::move(query.result);
}

void ObjectPicker::cast_object(
    CastQuery& query, unsigned layer, unsigned index, const Instance& instance
) const {
    // Skip lighting-only emitters, UI mobys, unknown models and objects faded out.
    if (instance.lighting_only || instance.model >= m_meshes.size() || instance.moby_light[3] > 1.5f
        || instance.tint[3] <= 0) {
        return;
    }

    const auto& mesh = m_meshes[instance.model];

    // The model has no triangles.
    if (mesh.nodes.empty()) {
        return;
    }

    Mat4 inv;

    // An object with a flat matrix cannot be hit.
    if (!inverse(instance.matrix, inv)) {
        return;
    }

    ObjectCast object{
        .instance = instance,
        .mesh = mesh,
        .layer = layer,
        .index = index,
        .origin = renderer::transform_point(inv, query.camera.position),
        .local_ray = direction(inv, query.ray),
        .skinned = instance.palette >= 0,
        .posed = {},
        .bounds = mesh.nodes[0].bounds,
    };

    // A first, cheap test, then for a skinned object its posed box: the ray must meet both.
    if (!near_object(query, object) || (object.skinned && !near_posed_box(query, object))) {
        return;
    }

    // A skinned object's faces move each frame: test each; a rigid one uses its BVH.
    if (object.skinned) {
        // Every face of the mesh.
        for (const auto& t : mesh.triangles) {
            test_face(query, object, t);
        }
    } else {
        walk_bvh(query, object);
    }
}

bool ObjectPicker::near_object(const CastQuery& query, const ObjectCast& object) {
    const auto& instance = object.instance;
    const auto& root = object.mesh.nodes[0].bounds;

    // A first, cheap test: a skinned object by the game's sphere around it in the world, a rigid
    // one by its BVH root's box in model space.
    if (object.skinned && instance.world_sphere[3] > 0) {
        const auto& sphere = instance.world_sphere;
        const float r = sphere[3];

        // The ray must meet the box around the sphere.
        return box(
            {sphere[0] - r, sphere[1] - r, sphere[2] - r},
            {sphere[0] + r, sphere[1] + r, sphere[2] + r},
            query.camera.position,
            query.ray,
            query.nearest
        );
    }

    // The ray must meet the rigid object's box.
    return object.skinned
           || box(root.low, root.high, object.origin, object.local_ray, query.nearest);
}

Vec3 ObjectPicker::cast_vertex(const CastQuery& query, ObjectCast& object, unsigned at) const {
    // A skinned vertex already posed in this cast is reused.
    if (auto found = object.posed.find(at); found != object.posed.end()) {
        return found->second;
    }

    const Vec3 p = posed_vertex(query.level, object.instance, query.palette, at);

    // Only skinned vertices are kept: they cost the joint sums.
    if (object.skinned) {
        object.posed.emplace(at, p);
    }

    return p;
}

bool ObjectPicker::near_posed_box(const CastQuery& query, ObjectCast& object) const {
    bool first = true;

    // Every face of the mesh.
    for (const auto& t : object.mesh.triangles) {
        // Each corner, posed and kept.
        for (auto at : t.vertices) {
            take_corner(object.bounds, cast_vertex(query, object, at), first);
        }
    }

    // The ray must meet the posed box.
    return box(
        object.bounds.low, object.bounds.high, object.origin, object.local_ray, query.nearest
    );
}

void ObjectPicker::walk_bvh(CastQuery& query, ObjectCast& object) const {
    const auto& mesh = object.mesh;
    // Walk the BVH from its root, depth first.
    std::vector<unsigned> stack{0};

    // Ends when every node the ray meets has been visited.
    while (!stack.empty()) {
        const unsigned at = stack.back();

        stack.pop_back();
        const auto& node = mesh.nodes[at];

        // The ray misses this node's box, or meets it past the nearest hit.
        if (!box(
                node.bounds.low, node.bounds.high, object.origin, object.local_ray, query.nearest
            )) {
            continue;
        }

        // A leaf tests its triangles; an inner node queues its two children.
        if (node.count) {
            // Each triangle of the leaf.
            for (unsigned i = node.first; i < node.first + node.count; ++i) {
                test_face(query, object, mesh.triangles[i]);
            }
        } else {
            stack.push_back(node.left);
            stack.push_back(node.right);
        }
    }
}

void ObjectPicker::test_face(CastQuery& query, ObjectCast& object, const Triangle& t) const {
    const auto& level = query.level;
    const auto& instance = object.instance;
    const auto& primitive = level.models[instance.model].primitives[t.primitive];
    const int material = primitive.material;
    const auto* bindings = query.materials ? query.materials : level.material_bindings.get();

    const bool original =
        bindings
        && bindings->original(level.material_model(instance.model), primitive.appearance_slot());

    // A face the material pass would not draw in the look `enhanced` picks is not hit.
    if (material >= 0 && std::size_t(material) < level.materials.size()
        && !material_pass_visible(primitive, level.materials[material], query.enhanced, original)) {
        return;
    }

    const std::array<Vec3, 3> face{
        cast_vertex(query, object, t.vertices[0]),
        cast_vertex(query, object, t.vertices[1]),
        cast_vertex(query, object, t.vertices[2])
    };
    auto distance = triangle(face, object.origin, object.local_ray, query.nearest);

    // The ray misses the face, or meets it past the nearest hit.
    if (!distance) {
        return;
    }

    query.nearest = (*distance)[0];
    query.result = face_hit(query, object, t, face, *distance);
}

PickHit ObjectPicker::face_hit(
    const CastQuery& query,
    const ObjectCast& object,
    const Triangle& t,
    const std::array<Vec3, 3>& face,
    std::array<float, 3> distance
) {
    const auto& level = query.level;
    const auto& instance = object.instance;
    const auto& primitive = level.models[instance.model].primitives[t.primitive];
    PickHit hit;

    hit.barycentric = {1 - distance[1] - distance[2], distance[1], distance[2]};
    hit.layer = Layer(object.layer);
    hit.instance = object.index;
    hit.model = instance.model;
    hit.primitive = t.primitive;
    hit.triangle = t.number;
    // The enhanced look reports its own material when the primitive has one.
    hit.material = query.enhanced && primitive.appearance_material >= 0
                       ? primitive.appearance_material
                       : primitive.material;
    hit.identity = instance.temporal_id;
    hit.distance = query.nearest;
    hit.name = level.models[instance.model].name;
    hit.object_position = {instance.matrix[12], instance.matrix[13], instance.matrix[14]};

    // The hit point in the world, along the ray from the camera.
    for (unsigned c = 0; c < 3; ++c) {
        hit.position[c] = query.camera.position[c] + query.ray[c] * query.nearest;
    }

    // The face's corners in the world.
    for (unsigned c = 0; c < 3; ++c) {
        hit.face[c] = renderer::transform_point(instance.matrix, face[c]);
    }

    hit.bounds = world_box(instance.matrix, object.bounds.low, object.bounds.high);
    name_hit(hit, level, object.layer == unsigned(Layer::Mobys));

    return hit;
}

namespace {

// Writes `text` to `out` as a JSON string, escaping quotes, backslashes and control characters.
void write_string(std::ostream& out, std::string_view text) {
    out << '"';

    // Escape quotes, backslashes and control characters as JSON wants.
    for (const unsigned char c : text) {
        // A quote or backslash takes a backslash before it.
        if (c == '"' || c == '\\') {
            out << '\\' << char(c);
        } else if (c < 32) {
            // A control character is written as a \u00XX escape.
            out << "\\u00" << "0123456789abcdef"[c >> 4] << "0123456789abcdef"[c & 15];
        } else {
            // Any other byte is written as it is.
            out << char(c);
        }
    }

    out << '"';
}

// Writes `p` to `out` as a JSON array of three numbers; NaN and infinity, which JSON lacks, as 0.
void write_vector(std::ostream& out, Vec3 p) {
    out << '[';

    // Three numbers, comma separated.
    for (unsigned i = 0; i < 3; ++i) {
        // A comma before every number but the first.
        if (i) {
            out << ',';
        }

        // JSON has no NaN or infinity, so those are written as 0.
        out << (std::isfinite(p[i]) ? p[i] : 0.f);
    }

    out << ']';
}

// Writes `h` to `out` as one JSON object, naming its class `class_name`.
void write_hit(std::ostream& out, const PickHit& h, std::string_view class_name) {
    out << "{\"layer\":";
    write_string(out, layer_name(h.layer));
    out << ",\"name\":";
    write_string(out, h.name);
    out << ",\"class_name\":";
    write_string(out, class_name);
    out << ",\"class_id\":" << h.class_id;
    out << ",\"instance\":" << h.instance << ",\"model\":" << h.model
        << ",\"primitive\":" << h.primitive << ",\"triangle\":" << h.triangle;
    out << ",\"material\":" << h.material << ",\"identity\":" << h.identity << ",\"texture\":";
    write_string(out, h.texture);
    out << ",\"distance\":" << h.distance << ",\"position\":";
    write_vector(out, h.position);
    out << ",\"object_position\":";
    write_vector(out, h.object_position);
    out << ",\"bounds\":[";

    // The box's 8 corners, comma separated.
    for (unsigned i = 0; i < 8; ++i) {
        // A comma before every corner but the first.
        if (i) {
            out << ',';
        }

        write_vector(out, h.bounds[i]);
    }

    out << "]}";
}

}  // namespace

std::string picker_report_json(
    const PickResult& result, bool enabled, std::string_view game, std::string_view class_name
) {
    std::ostringstream out;

    out.imbue(std::locale::classic());
    out << std::setprecision(9);
    out << "{\"schema\":1,\"enabled\":" << (enabled ? "true" : "false") << ",\"game\":";
    write_string(out, game);
    out << ",\"level\":" << result.level << ",\"tick\":" << result.tick << ",\"hit\":";

    // A disabled picker or a miss reports a null hit.
    if (!enabled || !result.hit) {
        out << "null";
    } else {
        write_hit(out, *result.hit, class_name);
    }

    out << "}\n";

    return out.str();
}
}  // namespace openrac::scene
