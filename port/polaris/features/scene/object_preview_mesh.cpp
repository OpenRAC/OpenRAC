// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The CPU half of object_preview.h: the checked copy of the selected model out of the level, its
// posing and framing, the studio's sphere, the orbit camera and the attachment frame, for the
// developer material studio. The GPU half is in object_preview.cpp.

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>

#include "polaris/features/scene/material_overrides.h"
#include "polaris/features/scene/object_preview.h"

namespace openrac::scene {
namespace {
// Normal-model transforms match the mesh shader, including nonuniform instance scales.
renderer::Vec3 normal_transform(const renderer::Mat4& m, renderer::Vec3 n) {
    const renderer::Vec3 a{m[0], m[1], m[2]};
    const renderer::Vec3 b{m[4], m[5], m[6]};
    const renderer::Vec3 c{m[8], m[9], m[10]};
    const auto x = renderer::cross(b, c);
    const auto y = renderer::cross(c, a);
    const auto z = renderer::cross(a, b);
    const float determinant = renderer::dot(a, x);
    renderer::Vec3 result{};

    // Degenerate instances have no meaningful transformed normal.
    if (std::abs(determinant) > 1e-12f) {
        // Solve for each normal component through the cofactors of the 3x3 part.
        for (unsigned i = 0; i < 3; ++i) {
            result[i] = (x[i] * n[0] + y[i] * n[1] + z[i] * n[2]) / determinant;
        }
    }

    return renderer::normalize(result);
}

// Copies one vertex through exactly the displayed weighted skin matrix, without world translation.
scene::Vertex pose_vertex(
    const scene::Vertex& source,
    const scene::Instance& instance,
    std::span<const renderer::Mat4> palette
) {
    scene::Vertex out = source;
    renderer::Vec3 p{source.position[0], source.position[1], source.position[2]};
    renderer::Vec3 n{source.normal[0], source.normal[1], source.normal[2]};
    float total = 0;

    // Sum the skin weights; a vertex with none is drawn rigid.
    for (const float weight : source.weights) {
        total += weight;
    }

    // A negative palette or zero weights denotes rigid geometry, as in mesh.vert.
    if (instance.palette >= 0 && total > 0) {
        renderer::Mat4 skin{};

        // Blend the up-to-four joint matrices the vertex is weighted to.
        for (unsigned j = 0; j < 4; ++j) {
            // An unused weight slot names no joint.
            if (source.weights[j] == 0) {
                continue;
            }

            const auto& joint = palette[std::size_t(instance.palette) + source.joints[j]];

            // Add this joint's weighted matrix into the skin matrix.
            for (unsigned c = 0; c < 16; ++c) {
                skin[c] += source.weights[j] * joint[c];
            }
        }

        p = renderer::transform_point(skin, p);
        n =
            {skin[0] * n[0] + skin[4] * n[1] + skin[8] * n[2],
             skin[1] * n[0] + skin[5] * n[1] + skin[9] * n[2],
             skin[2] * n[0] + skin[6] * n[1] + skin[10] * n[2]};
    }

    auto matrix = instance.matrix;

    matrix[12] = matrix[13] = matrix[14] = 0;  // Moving objects stay at the studio origin.
    p = renderer::transform_point(matrix, p);
    n = normal_transform(matrix, n);

    // Preserve per-instance colour and alpha independently of world lighting.
    for (unsigned c = 0; c < 4; ++c) {
        out.colour[c] *= instance.tint[c];
    }

    std::copy(p.begin(), p.end(), out.position);
    std::copy(n.begin(), n.end(), out.normal);

    return out;
}

// Preserve both colour and emissive maps while copying each referenced image only once.
void copy_image(
    int& image, const scene::LevelData& level, PreviewMesh& mesh, std::map<int, int>& remap
) {
    // Missing images keep the renderer's opaque white fallback.
    if (image < 0 || std::size_t(image) >= level.images.size()) {
        image = -1;
        return;
    }

    const auto [found, inserted] = remap.emplace(image, int(mesh.images.size()));

    // Copy an image only the first time a part refers to it; later parts reuse its new index.
    if (inserted) {
        mesh.images.push_back(level.images[std::size_t(image)]);
    }

    image = found->second;
}

// Validation stays separate from posing so a bad palette cannot partially replace a frozen pose.
bool valid_palette(const PreviewMesh& mesh, const scene::Instance& instance, std::size_t count) {
    // Negative palette selects the rigid path.
    if (instance.palette < 0) {
        return true;
    }

    // Every weighted joint of every source vertex must fall inside the palette.
    for (const auto& vertex : mesh.source) {
        // Check each of the vertex's four joint slots.
        for (unsigned j = 0; j < 4; ++j) {
            // A weighted joint past the palette's end would read past the span.
            if (vertex.weights[j] > 0
                && std::size_t(instance.palette) + vertex.joints[j] >= count) {
                return false;
            }
        }
    }

    return true;
}

// Frame the first displayed pose once; later animation keeps that stable studio scale and pivot.
void centre_mesh(PreviewMesh& mesh) {
    renderer::Vec3 low{};
    renderer::Vec3 high{};

    std::copy_n(mesh.vertices.front().position, 3, low.begin());
    high = low;

    // Find the box around the posed vertices.
    for (const auto& vertex : mesh.vertices) {
        // Widen the box on each axis.
        for (unsigned c = 0; c < 3; ++c) {
            low[c] = std::min(low[c], vertex.position[c]);
            high[c] = std::max(high[c], vertex.position[c]);
        }
    }

    float radius = 0;

    // The box's centre is the pivot; its half diagonal is the radius.
    for (unsigned c = 0; c < 3; ++c) {
        mesh.pivot[c] = (low[c] + high[c]) * .5f;
        radius += (high[c] - low[c]) * (high[c] - low[c]) * .25f;
    }

    mesh.radius =
        std::max(std::sqrt(radius), .001f);  // A point-sized marker still has a finite camera.
}

}  // namespace

const scene::Instance* preview_instance(
    const scene::LevelData& level, const scene::PickHit& hit, std::span<const scene::Instance> live
) {
    // A corrupt or stale report cannot index the layer array.
    if (unsigned(hit.layer) >= scene::kLayerCount) {
        return nullptr;
    }

    const auto instances =
        hit.layer == scene::Layer::Mobys
            ? live
            : std::span<const scene::Instance>(level.instances[unsigned(hit.layer)]);

    // Live indices change when objects disappear; use the captured stable identity instead.
    if (hit.layer == scene::Layer::Mobys && hit.identity) {
        // Find the live moby whose stable identity and model match the pick.
        for (const auto& instance : instances) {
            // Both must match, so a recycled identity on another model is not taken.
            if (instance.temporal_id == hit.identity && instance.model == hit.model) {
                return &instance;
            }
        }

        return nullptr;
    }

    return hit.instance < instances.size() && instances[hit.instance].model == hit.model
               ? &instances[hit.instance]
               : nullptr;
}

Result<void> preview_pose(
    PreviewMesh& mesh, const scene::Instance& instance, std::span<const renderer::Mat4> palette
) {
    // Validate the whole palette before replacing any part of the last displayed pose.
    if (!valid_palette(mesh, instance, palette.size())) {
        return unexpected(Error{"selected object's displayed joint palette is incomplete"});
    }

    mesh.instance = instance;
    mesh.bone_pose.assign(mesh.bones.size(), renderer::identity());

    // Each bone's frame is its palette matrix times its bind frame, or the bind frame alone.
    for (std::size_t j = 0; j < mesh.bones.size(); ++j) {
        // Joints the palette covers follow the displayed pose; the rest stay at their bind frame.
        if (instance.palette >= 0 && std::size_t(instance.palette) + j < palette.size()) {
            mesh.bone_pose[j] =
                renderer::multiply(palette[std::size_t(instance.palette) + j], mesh.bones[j].bind);
        } else {
            mesh.bone_pose[j] = mesh.bones[j].bind;
        }
    }

    mesh.vertices.resize(mesh.source.size());

    // Pose each source vertex, then move it into the studio's pivot-centred, radius-scaled space.
    for (std::size_t i = 0; i < mesh.source.size(); ++i) {
        auto vertex = pose_vertex(mesh.source[i], instance, palette);

        // Positions only; normals keep their length.
        for (unsigned c = 0; c < 3; ++c) {
            vertex.position[c] = (vertex.position[c] - mesh.pivot[c]) / mesh.radius;
        }

        mesh.vertices[i] = vertex;
    }

    return {};
}

namespace {

// Unrolls `p`'s indexed vertices of `level` onto `mesh`'s source, the range of its part. Fails on
// an index past the level's vertex table.
Result<void> unroll_primitive(const LevelData& level, const Primitive& p, PreviewMesh& mesh) {
    // Unroll the primitive's indexed vertices into the part's own range.
    for (unsigned j = 0; j < p.index_count; ++j) {
        const auto at = level.indices[p.first_index + j];

        // An index past the level's vertex table would read out of bounds.
        if (at >= level.vertices.size()) {
            return unexpected(Error{"selected model has an invalid vertex index"});
        }

        mesh.source.push_back(level.vertices[at]);
    }

    return {};
}

// Returns the material primitive `p` of `model` shows: its binding's surface in `materials`,
// unless `original` is retail chrome or it has none.
Material part_surface(
    const MaterialBindings* materials, unsigned model, const Primitive& p, const Material& original
) {
    const auto* binding = materials ? materials->find(model, p.material) : nullptr;

    return binding && !is_retail_chrome(original.metal, original.name) ? binding->surface()
                                                                       : original;
}

// Adds primitive `p` of `level` to `mesh` as a part of its own drawn with `surface`, copying its
// images into the mesh (`images` maps the level's to the mesh's) and unrolling its vertices.
// Fails on an index past the level's vertex table.
Result<void> add_part(
    const LevelData& level,
    const Primitive& p,
    const Material& surface,
    PreviewMesh& mesh,
    std::map<int, int>& images
) {
    PreviewPart part;

    part.material = surface;
    part.first = unsigned(mesh.source.size());
    part.count = p.index_count;
    part.source_material = p.material;
    part.source_image = part.material.image;
    part.source_emission = part.material.emission_image;
    copy_image(part.material.image, level, mesh, images);
    copy_image(part.material.emission_image, level, mesh, images);
    mesh.parts.push_back(part);

    return unroll_primitive(level, p, mesh);
}

// Poses `mesh` as `instance` with `palette`, centres it in the studio, and poses it again in the
// framed space. Fails when it cannot be posed.
Result<void> frame_mesh(
    PreviewMesh& mesh, const scene::Instance& instance, std::span<const renderer::Mat4> palette
) {
    auto posed = preview_pose(mesh, instance, palette);

    // The first pose gives the box that centre_mesh frames.
    if (!posed) {
        return unexpected(posed.error());
    }

    centre_mesh(mesh);
    posed = preview_pose(mesh, instance, palette);

    // Pose again so the vertices are in the framed space.
    if (!posed) {
        return unexpected(posed.error());
    }

    return {};
}

}  // namespace

Result<PreviewMesh> preview_mesh(
    const scene::LevelData& level,
    const scene::PickHit& hit,
    const scene::Instance& instance,
    std::span<const renderer::Mat4> palette,
    const MaterialBindings* materials
) {
    // The model must still exist and be the one the pick named.
    if (hit.model >= level.models.size() || instance.model != hit.model) {
        return unexpected(Error{"selected object no longer has a valid model"});
    }

    PreviewMesh mesh;

    mesh.bones = level.models[hit.model].bones;
    std::map<int, int> images;
    const auto& primitives = level.models[hit.model].primitives;
    const auto material_model = level.material_model(hit.model);

    // Copy each primitive the selection keeps, as one part with its own material.
    for (std::size_t i = 0; i < primitives.size(); ++i) {
        // Terrain selections isolate one fragment; props and characters keep every material.
        if (hit.layer == scene::Layer::Terrain && i != hit.primitive) {
            continue;
        }

        const auto& p = primitives[i];

        // A primitive whose indices or material lie outside the level's tables cannot be copied.
        if (std::size_t(p.first_index) + p.index_count > level.indices.size() || p.material < 0
            || std::size_t(p.material) >= level.materials.size()) {
            return unexpected(Error{"selected model has an invalid material or index range"});
        }

        const auto& original = level.materials[std::size_t(p.material)];

        const bool original_type =
            materials && materials->original(material_model, p.appearance_slot());

        // Skip a run the current material mode would not draw (retail chrome or enhanced-only).
        if (!material_pass_visible(p, original, materials != nullptr, original_type)) {
            continue;
        }

        const auto added =
            add_part(level, p, part_surface(materials, material_model, p, original), mesh, images);

        // A primitive that names a vertex the level lacks cannot be copied.
        if (!added) {
            return unexpected(added.error());
        }
    }

    // Every run was filtered out, so there is nothing to show.
    if (mesh.source.empty()) {
        return unexpected(Error{"selected object has no previewable triangles"});
    }

    const auto framed = frame_mesh(mesh, instance, palette);

    // A mesh that cannot be posed cannot be shown.
    if (!framed) {
        return unexpected(framed.error());
    }

    return mesh;
}

PreviewMesh preview_uv_sphere(
    const LevelData& level, int source_material, const Material& material
) {
    constexpr int kRings = 24;
    constexpr int kSegments = 48;

    const auto vertex = [](int ring, int segment) {
        const float u = float(segment) / kSegments;
        const float v = float(ring) / kRings;
        const float latitude = v * std::numbers::pi_v<float>;
        const float longitude = u * (2 * std::numbers::pi_v<float>);
        const float radial = std::sin(latitude);
        Vertex out{};
        out.position[0] = radial * std::cos(longitude);
        out.position[1] = radial * std::sin(longitude);
        out.position[2] = std::cos(latitude);
        std::copy_n(out.position, 3, out.normal);
        std::fill_n(out.colour, 4, 1.f);
        out.uv[0] = u;
        out.uv[1] = v;
        return out;
    };
    PreviewMesh mesh;

    mesh.vertices.reserve(std::size_t{kRings} * kSegments * 6);

    // Build each ring and segment cell as two triangles.
    for (int ring = 0; ring < kRings; ++ring) {
        // Each cell joins this ring and the next at this segment and the next.
        for (int segment = 0; segment < kSegments; ++segment) {
            const auto a = vertex(ring, segment);
            const auto b = vertex(ring + 1, segment);
            const auto c = vertex(ring + 1, segment + 1);
            const auto d = vertex(ring, segment + 1);

            mesh.vertices.insert(mesh.vertices.end(), {a, b, c, a, c, d});
        }
    }

    PreviewPart part;

    part.material = material;
    part.count = unsigned(mesh.vertices.size());
    part.source_material = source_material;
    part.source_image = material.image;
    part.source_emission = material.emission_image;
    std::map<int, int> images;

    copy_image(part.material.image, level, mesh, images);
    copy_image(part.material.emission_image, level, mesh, images);
    mesh.parts.push_back(std::move(part));

    return mesh;
}

void PreviewOrbit::move(float x, float y, float wheel) {
    yaw = std::remainder(yaw - x * .01f, 6.2831853f);     // One hundred pixels is one radian.
    pitch = std::clamp(pitch + y * .01f, -1.45f, 1.45f);  // Stay clear of the Z-up pole.
    distance = std::clamp(distance * std::exp(-wheel * .15f), 1.05f, 30.f);
}

renderer::Camera PreviewOrbit::camera(float aspect) const {
    renderer::Camera result;

    const renderer::Vec3 toward{
        std::cos(yaw) * std::cos(pitch), std::sin(yaw) * std::cos(pitch), std::sin(pitch)
    };
    renderer::Vec3 eye{};
    renderer::Vec3 forward{};

    // The eye sits `distance` out from the focus along the view direction, looking back at it.
    for (unsigned c = 0; c < 3; ++c) {
        eye[c] = focus[c] + toward[c] * distance;
        forward[c] = -toward[c];
    }

    result.position = eye;
    result.view = renderer::look_along(eye, forward, {0, 0, 1});
    result.projection =
        renderer::perspective_reversed(1.0471976f, std::max(aspect, .01f), .01f, 100.f);

    return result;
}

void PreviewOrbit::navigate(float x, float y, bool fly) {
    const auto before = camera(1).position;

    move(x, y, 0);

    // Free look turns about the eye, while Alt+left orbit turns about the inspected focus.
    if (fly) {
        const auto after = camera(1).position;

        // Shift the focus by how far the eye moved, so the eye stays put.
        for (unsigned c = 0; c < 3; ++c) {
            focus[c] += before[c] - after[c];
        }
    }
}

void PreviewOrbit::travel(const renderer::Vec3& movement) {
    const auto view = camera(1).view;
    const auto inverse = renderer::inverse_affine(view);

    // A view that cannot be inverted gives no camera axes to move along.
    if (!inverse) {
        return;
    }

    const auto world = renderer::transform_vector(*inverse, movement);

    // Move the focus by the movement turned into world axes.
    for (unsigned c = 0; c < 3; ++c) {
        focus[c] += world[c];
    }
}

std::optional<renderer::Mat4> preview_attachment(const PreviewMesh& mesh, int joint) {
    auto frame = mesh.instance.matrix;

    frame[12] = frame[13] = frame[14] = 0;

    // A joint frame is wanted; a negative joint means the object's own frame.
    if (joint >= 0) {
        // The joint must exist and be a named bone.
        if (std::size_t(joint) >= mesh.bone_pose.size()
            || mesh.bones[std::size_t(joint)].name.empty()) {
            return std::nullopt;
        }

        frame = renderer::multiply(frame, mesh.bone_pose[std::size_t(joint)]);
    }

    renderer::Vec3 offset{};

    // Move the pivot to the origin in radius units, as the posed vertices are.
    for (unsigned c = 0; c < 3; ++c) {
        offset[c] = -mesh.pivot[c] / mesh.radius;
    }

    return renderer::multiply(
        renderer::translation(offset), renderer::multiply(renderer::scale(1 / mesh.radius), frame)
    );
}
}  // namespace openrac::scene
