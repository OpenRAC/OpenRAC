// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The object picker's ray cast (object_picker.h): the per-model BVHs, the ray and box and
// triangle tests, the posing of skinned vertices, and the JSON report's writer.

#include "scene/object_picker.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>
#include <unordered_map>

#include "scene/material_overrides.h"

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
    Vec3 a{m[0], m[1], m[2]}, b{m[4], m[5], m[6]}, c{m[8], m[9], m[10]};
    Vec3 x = renderer::cross(b, c), y = renderer::cross(c, a), z = renderer::cross(a, b);
    float determinant = renderer::dot(a, x);

    // A flat or broken matrix has no inverse, and its object cannot be hit.
    if (!std::isfinite(determinant) || std::abs(determinant) < 1e-12f) {
        return false;
    }

    out = renderer::identity();

    // The 3x3 part's inverse has the cross products as its rows, over the determinant.
    for (unsigned i = 0; i < 3; ++i) {
        out[i * 4] = x[i] / determinant;
        out[i * 4 + 1] = y[i] / determinant;
        out[i * 4 + 2] = z[i] / determinant;
    }

    auto t = renderer::transform_point(out, {m[12], m[13], m[14]});

    // The inverse's translation takes the object's origin back to zero.
    for (unsigned i = 0; i < 3; ++i) {
        out[12 + i] = -t[i];
    }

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
    float near = .05f, far = limit;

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

        float a = (lo[i] - origin[i]) / ray[i], b = (hi[i] - origin[i]) / ray[i];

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

// The Moller-Trumbore ray and triangle test. Returns the distance along `ray` and the hit's
// weights on `b` and `c`, when the ray meets the triangle between 0.05 and `limit`.
std::optional<std::array<float, 3>> triangle(
    Vec3 a, Vec3 b, Vec3 c, Vec3 origin, Vec3 ray, float limit
) {
    auto e1 = minus(b, a), e2 = minus(c, a), p = renderer::cross(ray, e2);
    float determinant = renderer::dot(e1, p);

    // A ray in the triangle's plane, or a flat triangle, never hits it.
    if (std::abs(determinant) < 1e-10f) {
        return {};
    }

    auto t = minus(origin, a);
    float u = renderer::dot(t, p) / determinant;

    // The hit point's weight on `b` puts it outside the triangle.
    if (u < 0 || u > 1) {
        return {};
    }

    auto q = renderer::cross(t, e1);
    float v = renderer::dot(ray, q) / determinant;

    // The weight on `c`, or the two together, put it outside the triangle.
    if (v < 0 || u + v > 1) {
        return {};
    }

    float distance = renderer::dot(e2, q) / determinant;

    // A hit nearer than 0.05 or not before `limit` does not count.
    return std::isfinite(distance) && distance >= .05f && distance < limit
               ? std::optional(std::array<float, 3>{distance, u, v})
               : std::nullopt;
}
}  // namespace

void ObjectPicker::clear() {
    m_meshes.clear();
}

unsigned ObjectPicker::build(Mesh& mesh, const LevelData& level, unsigned begin, unsigned end) {
    const float infinity = std::numeric_limits<float>::infinity();
    Bounds bounds{{infinity, infinity, infinity}, {-infinity, -infinity, -infinity}};

    // Grow the box around every corner of the node's triangles.
    for (unsigned i = begin; i < end; ++i) {
        // The triangle's three corners.
        for (auto vertex : mesh.triangles[i].vertices) {
            // Widen the box on each axis to take the corner.
            for (unsigned c = 0; c < 3; ++c) {
                float value = level.vertices[vertex].position[c];

                bounds.low[c] = std::min(bounds.low[c], value);
                bounds.high[c] = std::max(bounds.high[c], value);
            }
        }
    }

    unsigned at = unsigned(mesh.nodes.size());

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
        unsigned middle = begin + (end - begin) / 2;

        std::nth_element(
            mesh.triangles.begin() + begin,
            mesh.triangles.begin() + middle,
            mesh.triangles.begin() + end,
            [&](const auto& a, const auto& b) { return centroid(a) < centroid(b); }
        );
        unsigned left = build(mesh, level, begin, middle), right = build(mesh, level, middle, end);

        mesh.nodes[at].left = left;
        mesh.nodes[at].right = right;
        mesh.nodes[at].count = 0;
    }

    return at;
}

void ObjectPicker::load(const LevelData& level) {
    m_meshes.resize(level.models.size());

    // One mesh per model, in the level's model order.
    for (unsigned m = 0; m < level.models.size(); ++m) {
        auto& mesh = m_meshes[m];

        // Every primitive's triangles go into the model's one mesh.
        for (unsigned p = 0; p < level.models[m].primitives.size(); ++p) {
            const auto& primitive = level.models[m].primitives[p];

            // Each three indices make one triangle.
            for (unsigned i = 0; i + 2 < primitive.index_count; i += 3) {
                // A primitive running past the level's index buffer is cut short there.
                if (std::size_t(primitive.first_index) + i + 2 >= level.indices.size()) {
                    break;
                }

                Triangle t{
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
    for (float w : source.weights) {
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

            std::size_t joint = std::size_t(instance.palette) + source.joints[j];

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

    auto bounds = mesh.nodes[0].bounds;

    // A skinned object's box comes from its posed faces, terrain's from the hit primitive's faces
    // only; the rest use the BVH root's box.
    if (instance->palette >= 0 || hit.layer == Layer::Terrain) {
        bool first = true;

        // The faces that make up the box.
        for (const auto& t : mesh.triangles) {
            // Terrain's box covers only the hit primitive's faces.
            if (hit.layer == Layer::Terrain && t.primitive != hit.primitive) {
                continue;
            }

            // Each corner of the face, posed.
            for (auto at : t.vertices) {
                auto p = posed_vertex(level, *instance, palette, at);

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
        }
    }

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

    // The box's 8 corners: bit k of `c` picks the high side on axis k.
    for (unsigned c = 0; c < 8; ++c) {
        Vec3 p;

        // Each axis takes the low or high side by its bit.
        for (unsigned k = 0; k < 3; ++k) {
            p[k] = (c & (1u << k)) ? bounds.high[k] : bounds.low[k];
        }

        hit.bounds[c] = renderer::transform_point(instance->matrix, p);
    }

    auto delta = minus(hit.position, camera.position);

    hit.distance = std::sqrt(renderer::dot(delta, delta));

    return true;
}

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

    Vec3 ray = renderer::normalize(
        {v[0] * view_ray[0] + v[1] * view_ray[1] + v[2] * view_ray[2],
         v[4] * view_ray[0] + v[5] * view_ray[1] + v[6] * view_ray[2],
         v[8] * view_ray[0] + v[9] * view_ray[1] + v[10] * view_ray[2]}
    );

    // A broken camera gives no usable ray, so nothing is hit.
    if (!std::all_of(ray.begin(), ray.end(), [](float value) { return std::isfinite(value); })
        || renderer::dot(ray, ray) < .5f) {
        return {};
    }

    std::optional<PickHit> result;
    float nearest = 2000;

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
            const auto& instance = instances[index];

            // Skip lighting-only emitters, UI mobys, unknown models and objects faded out.
            if (instance.lighting_only || instance.model >= m_meshes.size()
                || instance.moby_light[3] > 1.5f || instance.tint[3] <= 0) {
                continue;
            }

            const auto& mesh = m_meshes[instance.model];

            // The model has no triangles.
            if (mesh.nodes.empty()) {
                continue;
            }

            Mat4 inv;

            // An object with a flat matrix cannot be hit.
            if (!inverse(instance.matrix, inv)) {
                continue;
            }

            Vec3 origin = renderer::transform_point(inv, camera.position),
                 local_ray = direction(inv, ray);
            bool skinned = instance.palette >= 0;

            // A first, cheap test: a skinned object by the game's sphere around it in the world,
            // a rigid one by its BVH root's box in model space.
            if (skinned && instance.world_sphere[3] > 0) {
                const auto& sphere = instance.world_sphere;
                float r = sphere[3];

                // The ray misses the box around the sphere.
                if (!box(
                        {sphere[0] - r, sphere[1] - r, sphere[2] - r},
                        {sphere[0] + r, sphere[1] + r, sphere[2] + r},
                        camera.position,
                        ray,
                        nearest
                    )) {
                    continue;
                }
            } else if (!skinned
                       // The ray misses the rigid object's box.
                       && !box(
                           mesh.nodes[0].bounds.low,
                           mesh.nodes[0].bounds.high,
                           origin,
                           local_ray,
                           nearest
                       )) {
                continue;
            }

            std::unordered_map<unsigned, Vec3> posed;

            auto vertex = [&](unsigned at) {
                // A skinned vertex already posed in this cast is reused.
                if (auto found = posed.find(at); found != posed.end()) {
                    return found->second;
                }

                Vec3 p = posed_vertex(level, instance, palette, at);

                // Only skinned vertices are kept: they cost the joint sums.
                if (skinned) {
                    posed.emplace(at, p);
                }

                return p;
            };
            Bounds posed_bounds = mesh.nodes[0].bounds;

            // A skinned object's box is made from its posed vertices, and the ray must meet it.
            if (skinned) {
                bool first = true;

                // Every face of the mesh.
                for (const auto& t : mesh.triangles) {
                    // Each corner, posed and kept.
                    for (auto at : t.vertices) {
                        auto p = vertex(at);

                        // The first corner starts the box; the rest widen it.
                        if (first) {
                            posed_bounds = {p, p};
                            first = false;
                        } else {
                            // Widen the box on each axis to take the corner.
                            for (unsigned c = 0; c < 3; ++c) {
                                posed_bounds.low[c] = std::min(posed_bounds.low[c], p[c]);
                                posed_bounds.high[c] = std::max(posed_bounds.high[c], p[c]);
                            }
                        }
                    }
                }

                // The ray misses the posed box.
                if (!box(posed_bounds.low, posed_bounds.high, origin, local_ray, nearest)) {
                    continue;
                }
            }

            // Tests one face against the ray and, when it is the nearest so far, makes it the hit.
            auto test = [&](const Triangle& t) {
                const auto& primitive = level.models[instance.model].primitives[t.primitive];
                const int material = primitive.material;
                const auto* bindings = materials ? materials : level.material_bindings.get();
                const bool original =
                    bindings && bindings->original(instance.model, primitive.appearance_slot());

                // A face the material pass would not draw in the look `enhanced` picks is not hit.
                if (material >= 0 && std::size_t(material) < level.materials.size()
                    && !material_pass_visible(
                        primitive, level.materials[material], enhanced, original
                    )) {
                    return;
                }

                std::array<Vec3, 3> face{
                    vertex(t.vertices[0]), vertex(t.vertices[1]), vertex(t.vertices[2])
                };
                auto distance = triangle(face[0], face[1], face[2], origin, local_ray, nearest);

                // The ray misses the face, or meets it past the nearest hit.
                if (!distance) {
                    return;
                }

                nearest = (*distance)[0];
                PickHit hit;
                hit.barycentric =
                    {1 - (*distance)[1] - (*distance)[2], (*distance)[1], (*distance)[2]};
                hit.layer = Layer(layer);
                hit.instance = index;
                hit.model = instance.model;
                hit.primitive = t.primitive;
                hit.triangle = t.number;
                // The enhanced look reports its own material when the primitive has one.
                hit.material = enhanced && primitive.appearance_material >= 0
                                   ? primitive.appearance_material
                                   : material;
                hit.identity = instance.temporal_id;
                hit.distance = nearest;
                hit.name = level.models[instance.model].name;
                hit.object_position =
                    {instance.matrix[12], instance.matrix[13], instance.matrix[14]};

                // The hit point in the world, along the ray from the camera.
                for (unsigned c = 0; c < 3; ++c) {
                    hit.position[c] = camera.position[c] + ray[c] * nearest;
                }

                // The face's corners in the world.
                for (unsigned c = 0; c < 3; ++c) {
                    hit.face[c] = renderer::transform_point(instance.matrix, face[c]);
                }

                // The posed box's 8 corners: bit k of `c` picks the high side on axis k.
                for (unsigned c = 0; c < 8; ++c) {
                    Vec3 p;

                    // Each axis takes the low or high side by its bit.
                    for (unsigned k = 0; k < 3; ++k) {
                        p[k] = (c & (1u << k)) ? posed_bounds.high[k] : posed_bounds.low[k];
                    }

                    hit.bounds[c] = renderer::transform_point(instance.matrix, p);
                }

                // A moby hit names its class: the class whose model it is.
                if (layer == unsigned(Layer::Mobys)) {
                    // Search the level's moby classes.
                    for (const auto& [id, model] : level.moby_classes) {
                        // The first class with this model is the one reported.
                        if (model.first == instance.model) {
                            hit.class_id = id;
                            break;
                        }
                    }
                }

                // A hit with a known material reports its image's path.
                if (hit.material >= 0 && unsigned(hit.material) < level.materials.size()) {
                    int image = level.materials[unsigned(hit.material)].image;

                    // The material has an image the level knows.
                    if (image >= 0 && unsigned(image) < level.image_paths.size()) {
                        hit.texture = level.image_paths[unsigned(image)];
                    }
                }

                result = std::move(hit);
            };

            // A skinned object's faces move each frame: test each; a rigid one uses its BVH.
            if (skinned) {
                // Every face of the mesh.
                for (const auto& t : mesh.triangles) {
                    test(t);
                }
            } else {
                // Walk the BVH from its root, depth first.
                std::vector<unsigned> stack{0};

                // Ends when every node the ray meets has been visited.
                while (!stack.empty()) {
                    unsigned at = stack.back();

                    stack.pop_back();
                    const auto& node = mesh.nodes[at];

                    // The ray misses this node's box, or meets it past the nearest hit.
                    if (!box(node.bounds.low, node.bounds.high, origin, local_ray, nearest)) {
                        continue;
                    }

                    // A leaf tests its triangles; an inner node queues its two children.
                    if (node.count) {
                        // Each triangle of the leaf.
                        for (unsigned i = node.first; i < node.first + node.count; ++i) {
                            test(mesh.triangles[i]);
                        }
                    } else {
                        stack.push_back(node.left);
                        stack.push_back(node.right);
                    }
                }
            }
        }
    }

    // Fill the hit's box and distance the way refresh does each frame.
    if (result) {
        refresh(level, live, palette, camera, *result);
    }

    return result;
}

std::string picker_report_json(
    const PickResult& result, bool enabled, std::string_view game, std::string_view class_name
) {
    std::ostringstream out;

    out.imbue(std::locale::classic());
    out << std::setprecision(9);
    auto string = [&](std::string_view text) {
        out << '"';

        // Escape quotes, backslashes and control characters as JSON wants.
        for (unsigned char c : text) {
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
    };
    auto vector = [&](Vec3 p) {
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
    };
    out << "{\"schema\":1,\"enabled\":" << (enabled ? "true" : "false") << ",\"game\":";
    string(game);
    out << ",\"level\":" << result.level << ",\"tick\":" << result.tick << ",\"hit\":";

    // A disabled picker or a miss reports a null hit.
    if (!enabled || !result.hit) {
        out << "null";
    } else {
        // The hit's fields as one JSON object.
        const auto& h = *result.hit;

        out << "{\"layer\":";
        string(layer_name(h.layer));
        out << ",\"name\":";
        string(h.name);
        out << ",\"class_name\":";
        string(class_name);
        out << ",\"class_id\":" << h.class_id;
        out << ",\"instance\":" << h.instance << ",\"model\":" << h.model
            << ",\"primitive\":" << h.primitive << ",\"triangle\":" << h.triangle;
        out << ",\"material\":" << h.material << ",\"identity\":" << h.identity << ",\"texture\":";
        string(h.texture);
        out << ",\"distance\":" << h.distance << ",\"position\":";
        vector(h.position);
        out << ",\"object_position\":";
        vector(h.object_position);
        out << ",\"bounds\":[";

        // The box's 8 corners, comma separated.
        for (unsigned i = 0; i < 8; ++i) {
            // A comma before every corner but the first.
            if (i) {
                out << ',';
            }

            vector(h.bounds[i]);
        }

        out << "]}";
    }

    out << "}\n";

    return out.str();
}
}  // namespace openrac::scene
